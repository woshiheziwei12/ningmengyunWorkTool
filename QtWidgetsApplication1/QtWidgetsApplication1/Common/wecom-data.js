// Called inside the official editor with the signed-in member's permissions.
(function documentRequest(request) {
    const fail = (code, message, stage = code) => ({ok: false, code, message, stage});
    const url = new URL(request.url);
    const here = new URL(location.href);
    // A missing editor alone does not prove that login has expired.
    const loginPage = (here.hostname === 'doc.weixin.qq.com' && /^\/login(?:\/|$)/.test(here.pathname)) ||
        (['open.weixin.qq.com', 'open.work.weixin.qq.com', 'login.work.weixin.qq.com'].includes(here.hostname) &&
            /^\/(?:connect|wwopen|login|wework_admin\/ww_mt_qr_login)(?:\/|$)/.test(here.pathname));
    if (here.protocol === 'https:' && loginPage)
        return fail('login_required', '当前文档需要重新登录或完成验证，请点击扫码登录，完成后重试原请求。');
    if (here.origin !== url.origin || here.pathname !== url.pathname)
        return fail("not_ready", "等待企业微信登录或打开目标文档。", "document_redirect");
    const editor = window.getEditorService?.()?.getActiveEditor?.();
    const table = editor?.getCurrentTable?.();
    const view = editor?.getCurrentView?.();
    if (!table || !view) return fail("not_ready", "等待智能表格加载或确认访问权限。", "editor_unavailable");
    if ((url.searchParams.has("tab") && url.searchParams.get("tab") !== table.id) ||
        (url.searchParams.has("viewId") && url.searchParams.get("viewId") !== view.id))
        return fail("not_ready", "指定页签或视图尚未就绪。", "view_mismatch");
    const app = window.ContainerApp;
    const network = app?.networkStatus;
    const online = typeof network?.isOnline === "function" ? network.isOnline() : network?.isOnline;
    const revision = app?.dataFlowController?.dataCenter?.getBaseVersion?.();
    if (online !== true || !Number.isSafeInteger(revision) || revision < (request.minRevision || 0))
        return fail("not_ready", "等待企微协作通道连接并同步文档版本。", "sync_pending");
    const identity = {documentId: url.pathname.split("/").pop(), sheetId: table.id, viewId: view.id, revision};
    const success = data => ({ok: true, ...identity, ...data});
    if (request.action === "sync") return success({});
    const fields = new Map(view.getCanReadFields().map(f => [f.id, f]));
    const ids = view.getEffectiveRecordIds();
    const records = new Set(ids);
    const permission = editor.getCore().permissionService;
    const can = (action, recordId, fieldId) => permission.getPermissionStatus(action,
        {tableId: table.id, viewId: view.id, recordId, fieldId}) === true;
    const textOf = (f, id) => (f.getStandardCell(id).data || []).map(v => v.text ?? "").join("");
    if (request.action === "schema") {
        return success({title: document.title, fields: Array.from(fields.values(), f =>
            ({id: f.id, name: f.getTitle(), type: f.getType()})), viewRecordCount: ids.length});
    }
    function recordError(id) {
        if (!records.has(id)) return fail("record_not_in_view", "记录不在当前视图内。");
        if (!table.getRecordByRecordId(id)) return fail("record_not_loaded", "该记录尚未加载。");
    }
    if (request.action === "read") {
        const fieldIds = request.fieldIds || [];
        if (fieldIds.some(id => !fields.has(id))) return fail("unknown_field", "字段不存在或当前账号无法读取。");
        const start = request.offset || 0;
        let candidates = ids;
        if (request.match) {
            const {fieldId, text} = request.match;
            const field = fields.get(fieldId);
            if (!field) return fail('unknown_field', '匹配字段不存在或当前账号无法读取。');
            candidates = [];
            for (const id of ids) {
                const error = recordError(id);
                if (error) return error;
                if (!can('canReadCell', id, fieldId)) return fail('access_denied', '当前账号没有匹配字段的读取权限。');
                if (textOf(field, id) === text) candidates.push(id);
            }
        }
        const selected = request.recordIds || candidates.slice(start, start + (request.limit || 50));
        const rows = [];
        for (const id of selected) {
            const error = recordError(id);
            if (error) return error;
            const values = Object.create(null);
            for (const fid of fieldIds) {
                if (!can("canReadCell", id, fid)) return fail("access_denied", "当前账号没有该单元格的读取权限。");
                const f = fields.get(fid);
                values[fid] = {text: textOf(f, id), value: f.getCellValue?.(id) ?? null};
            }
            rows.push({recordId: id, values});
        }
        return success({records: rows, nextOffset: !request.recordIds && start + rows.length < candidates.length ? start + rows.length : null});
    }
    const changes = request.changes;
    const batch = Object.create(null);
    let changed = 0;
    // Object field order can change after serialization by the server.
    function equal(a, b) {
        if (a === b) return true;
        if (!a || !b || typeof a !== "object" || typeof b !== "object" || Array.isArray(a) !== Array.isArray(b)) return false;
        const keys = Object.keys(a);
        return keys.length === Object.keys(b).length && keys.every(k => Object.hasOwn(b, k) && equal(a[k], b[k]));
    }
    function normalizedText(value) {
        if (!Array.isArray(value)) return value;
        return value.map(run => {
            if (!run || run.type !== 'text' || !run.format || typeof run.format !== 'object' || Array.isArray(run.format)) return run;
            const normalized = {...run, format: {...run.format}};
            // These four explicit false flags are the defaults observed in the
            // server readback. Keep true styles, links and unknown metadata strict.
            for (const key of ['bold', 'italic', 'strikeThrough', 'underline'])
                if (normalized.format[key] === false) delete normalized.format[key];
            if (Object.keys(normalized.format).length === 0) delete normalized.format;
            return normalized;
        });
    }
    for (const change of changes) {
        const {recordId, fieldId} = change;
        const error = recordError(recordId);
        if (error) return error;
        const field = fields.get(fieldId);
        if (!field || !can("canReadCell", recordId, fieldId)) return fail("access_denied", "无法读取指定字段。");
        const isText = Object.hasOwn(change, "text");
        if (isText && field.getType() !== 1) return fail("invalid_value", "text 仅用于文本字段，其他字段请传原生 value。");
        const value = isText ? [{type: "text", text: change.text}] : change.value;
        // Compare the JSON representation returned by read(). SDK rich-text objects can
        // include undefined properties which are absent from the public result.
        const current = JSON.parse(JSON.stringify(field.getCellValue(recordId) ?? null));
        const same = isText ? textOf(field, recordId) === change.text : field.getType() === 1
            ? equal(normalizedText(current), normalizedText(value)) : equal(current, value);
        if (request.action === "verify") {
            if (!same) return fail("verification_failed", "重新读取后，目标单元格与请求值不一致。");
            continue;
        }
        if (!can("canEditCell", recordId, fieldId)) return fail("access_denied", "当前账号没有目标单元格的编辑权限。");
        if (Object.hasOwn(change, "expected") && !equal(current, change.expected))
            return fail("conflict", "目标单元格已变化，请重新读取后提交。");
        if (value !== null && !field.isCellValidated(value)) return fail("invalid_value", "值与字段类型不匹配。");
        if (!same) {
            (batch[recordId] ||= Object.create(null))[fieldId] = {value};
            changed++;
        }
    }
    if (request.action === "verify") {
        if (!navigator.onLine) return fail("verification_failed", "文档离线，无法核实保存结果。");
        return success({verified: true, cells: changes.length, changes: changes.map(({recordId, fieldId}) =>
            ({recordId, fieldId, text: textOf(fields.get(fieldId), recordId)}))});
    }
    if (request.action !== "write") return fail("invalid_request", "未知文档操作。");
    if (!changed) return success({changed: 0});
    const commands = editor.getCore().requestApi;
    if (!commands.checkAppEditable().isSuccess) return fail("permission_pending", "企微尚未确认此文档的编辑权限。");
    if (!commands.isRequestMapLoaded()) {
        // The interactive editor lazy-loads its editing commands on first use.
        if (!window.__lemonWecomCommandLoad) {
            window.__lemonWecomCommandLoad = {failed: false};
            commands.loadRequestMap().catch(() => { window.__lemonWecomCommandLoad.failed = true; });
        }
        return window.__lemonWecomCommandLoad.failed
            ? fail("adapter_error", "加载企微编辑命令失败。") : fail("not_ready", "等待企微编辑命令加载。");
    }
    // Use the same permission-checked record command as the cell editor. Several field
    // changes on one record travel together, irrespective of the active selection.
    const submittedRecordIds = [];
    const api = editor.getBehaviorApi();
    for (const [recordId, delta] of Object.entries(batch)) {
        const result = api.setRecord({tableId: table.id, viewId: view.id, recordId, delta: {...delta}});
        if (result?.isSuccess !== true) {
            const code = submittedRecordIds.length ? "partial_write" : (result?.isSuccess === false ? "write_rejected" : "write_state_unknown");
            return {...fail(code, "请读取目标记录核对结果。" + String(result?.error?.message || "").slice(0,250)),
                details: {submittedRecordIds, failedRecordId: recordId}};
        }
        submittedRecordIds.push(recordId);
    }
    return success({changed});
})
