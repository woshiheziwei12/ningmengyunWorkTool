const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const { test } = require('node:test');

const adapter = fs.readFileSync(path.join(__dirname, '../QtWidgetsApplication1/Common/wecom-data.js'), 'utf8');
const url = 'https://doc.weixin.qq.com/smartsheet/sample?tab=tab1&viewId=view1';

function fixture({online = true, revision = 7, normalizeText = false, denyRead = false} = {}) {
    const values = new Map();
    const writes = [];
    const field = {
        id: 'field1', getTitle: () => '备注', getType: () => 1,
        isCellValidated: Array.isArray, getCellValue: id => values.get(id),
        getStandardCell: id => ({ data: values.get(id) || [] }),
    };
    const editor = {
        getCurrentTable: () => ({ id: 'tab1', getRecordByRecordId: () => ({}) }),
        getCurrentView: () => ({ id: 'view1', getCanReadFields: () => [field], getEffectiveRecordIds: () => ['r1', 'r2'] }),
        getCore: () => ({
            permissionService: { getPermissionStatus: (key, target) =>
                !(denyRead && key === 'canReadCell' && target.recordId === 'r2') && (key !== 'canEditCell' || target.recordId !== 'r2') },
            requestApi: { checkAppEditable: () => ({isSuccess: true}), isRequestMapLoaded: () => true },
        }),
        getBehaviorApi: () => ({ setRecord(batch) {
            writes.push(batch);
            const value = batch.delta.field1.value;
            values.set(batch.recordId, value?.map(item => ({...item, transient: undefined,
                ...(normalizeText ? {format: {bold:false, italic:false, strikeThrough:false, underline:false, ...item.format}} : {})})) ?? null);
            return {isSuccess: true};
        } }),
    };
    const run = vm.runInNewContext(adapter, {
        URL, location: {href: url}, navigator: {onLine: true}, document: {title: '表'}, window: {
            getEditorService: () => ({getActiveEditor: () => editor}),
            ContainerApp: {networkStatus: {isOnline: () => online}, dataFlowController: {dataCenter: {getBaseVersion: () => revision}}},
        },
    });
    return {writes, call: request => run({url, ...request})};
}
const change = {recordId: 'r1', fieldId: 'field1', text: '完成'};

test('rich-text verification accepts server-filled default styles but preserves meaningful differences', () => {
    const f = fixture({normalizeText: true});
    const changes = [{recordId:'r1', fieldId:'field1', value:[{type:'text', text:'existing'}, {type:'text', text:'\nappended'}]}];
    assert.equal(f.call({action:'write', changes}).changed, 1);
    assert.equal(f.call({action:'verify', changes}).verified, true);
    assert.equal(f.call({action:'write', changes}).changed, 0);
    const different = format => [{...changes[0], value:[{type:'text', text:'existing', format}, {type:'text', text:'\nappended'}]}];
    assert.equal(f.call({action:'verify', changes:different({bold:true})}).code, 'verification_failed');
    assert.equal(f.call({action:'verify', changes:different({customStyle:false})}).code, 'verification_failed');
});

test('read can locate a record and return selected fields in one call within the authorized view', () => {
    const f = fixture();
    f.call({action:'write', changes:[change]});
    const result = f.call({action:'read', match:{fieldId:'field1', text:'完成'}, fieldIds:['field1']});
    assert.equal(result.records.length, 1);
    assert.equal(result.records[0].recordId, 'r1');
    assert.equal(result.records[0].values.field1.text, '完成');
    assert.equal(f.call({action:'read', match:{fieldId:'field1', text:'missing'}}).records.length, 0);
    assert.equal(f.call({action:'read', match:{fieldId:'hidden', text:'x'}}).code, 'unknown_field');
    assert.equal(fixture({denyRead:true}).call({action:'read', match:{fieldId:'field1',text:''}}).code, 'access_denied');
});

test('only explicit official login redirects request reauthentication', () => {
    function page(href) {
        return vm.runInNewContext(adapter, {URL, location: {href}, window: {}})({url, action: 'schema'});
    }
    assert.equal(page('https://doc.weixin.qq.com/login?redirect=private').code, 'login_required');
    assert.equal(page('https://open.work.weixin.qq.com/wwopen/sso/qrConnect?state=private').code, 'login_required');
    assert.equal(page(url).stage, 'editor_unavailable');
    assert.equal(page(url).code, 'not_ready');
    assert.equal(page('https://example.test/login').code, 'not_ready');
});

test('waits for the live session and requested revision before reading, writing or verifying', () => {
    for (const state of [{online: false, revision: 8}, {online: true, revision: 7}]) {
        const f = fixture(state);
        for (const action of ['read', 'write', 'verify'])
            assert.equal(f.call({action, changes: [change], minRevision: 8}).code, 'not_ready');
        assert.equal(f.writes.length, 0);
    }
    assert.equal(fixture({revision: 8}).call({action: 'read', minRevision: 8}).revision, 8);
});

test('merged reads reject a changed live view before returning any records', () => {
    const f = fixture();
    for (const action of ['read', 'schema']) {
        for (const target of [url.replace('tab1', 'other'), url.replace('view1', 'other')]) {
            const result = f.call({action, url:target, fieldIds:['field1']});
            assert.equal(result.stage, 'view_mismatch');
            assert.equal(result.records, undefined);
            assert.equal(result.fields, undefined);
        }
        assert.equal(f.call({action, url:url + '#position'}).ok, true);
        assert.equal(fixture({online:false}).call({action}).stage, 'sync_pending');
    }
    assert.equal(f.writes.length, 0);
});

test('checks every record before submitting a batch', () => {
    const f = fixture();
    const result = f.call({action: 'write', changes: [change, {...change, recordId: 'r2'}]});
    assert.equal(result.code, 'access_denied');
    assert.equal(f.writes.length, 0);
    assert.equal(f.call({action: 'write', changes: [{...change, expected: 'old'}]}).code, 'conflict');
    assert.equal(f.writes.length, 0);
});

test('direct addressing, idempotent assignment and independent value comparison', () => {
    const f = fixture();
    assert.equal(f.call({action: 'write', changes: [{...change, expected: null}]}).changed, 1);
    assert.equal(f.call({action: 'write', changes: [change]}).changed, 0);
    assert.equal(f.writes.length, 1);
    assert.equal(f.call({action: 'verify', changes: [change]}).verified, true);
    assert.equal(f.call({action: 'verify', changes: [{...change, text: 'other'}]}).code, 'verification_failed');
    const result = f.call({action: 'read', recordIds: ['r1'], fieldIds: ['field1']});
    assert.equal(result.records[0].values.field1.text, '完成');
    const expected = JSON.parse(JSON.stringify(result.records[0].values.field1.value));
    assert.equal(f.call({action: 'write', changes: [{...change, expected, text: ''}]}).changed, 1);
});

test('rejects a different view and limits reads to authorized fields and visible records', () => {
    const f = fixture();
    assert.equal(f.call({action: 'schema', url: url.replace('view1', 'other')}).code, 'not_ready');
    assert.equal(f.call({action: 'read', recordIds: ['other']}).code, 'record_not_in_view');
    assert.equal(f.call({action: 'read', fieldIds: ['hidden']}).code, 'unknown_field');
    assert.equal(f.call({action: 'read', limit: 1}).nextOffset, 1);
});
