using System.Text.Json;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;
using static Checks;

sealed partial class RetryService
{
    sealed record Row(string Action,string Id,string Name,string Path,string Sha,long Size,JsonArray Owners)
    {
        public string Key="";
    }

    static JsonObject ValidateSelector(JsonObject q)
    {
        var kind=q.Text("type");
        string[] fields=kind switch {
            "Voucher"=>["date","group","number"], "Invoice"=>["number","code","date","direction"],
            "Journal"=>["date","receipt","kind","account","line"], "Asset"=>["number","kind","period"],
            "Salary"=>["period","batch","line"], _=>throw new InvalidDataException("单据类型无效")};
        Require(q[fields[0]]!=null && q.All(p=>p.Key is "type" or "side" || fields.Contains(p.Key)),"请补全或核对单据条件");
        foreach(var field in q.ToArray()) {
            if(field.Value is JsonValue value && value.TryGetValue<int>(out int n) &&
                (field.Key=="line" || kind=="Voucher" && field.Key=="number")) q[field.Key]=n.ToString();
            Key(q[field.Key]?.GetValue<string>()??"");
        }
        Require(q.Text("side") is "" or "source" or "target","编号来源无效");
        Require(q.Text("direction") is "" or "Purchase" or "Sales","发票方向请填写 Purchase 或 Sales");
        if(q["line"]!=null) Require(Regex.IsMatch(q.Text("line"),@"^[0-9]{1,40}$"),"行号无效");
        foreach(var (field,format) in new[]{("date","yyyy-MM-dd"),("period","yyyy-MM")})
            if(q[field]!=null) Require(DateTime.TryParseExact(q.Text(field),format,System.Globalization.CultureInfo.InvariantCulture,
                System.Globalization.DateTimeStyles.None,out _),"单据日期或期间无效");
        if(kind=="Voucher") Require(q["group"]!=null && Regex.IsMatch(q.Text("number"),@"^[0-9]{1,40}$"),"请填写凭证字和数字凭证号");
        if(kind=="Journal") Require((q["receipt"]!=null || q["kind"]!=null && q["account"]!=null && q["line"]!=null)
            && q.Text("kind") is "" or "Cash" or "Bank","请提供日记账日期和单据号，或完整序号");
        if(kind=="Asset") Require(q.Text("kind") is "" or "Fixed" or "Intangible" or "Deferred","资产类型请填写 Fixed、Intangible 或 Deferred");
        return q;
    }

    async Task<JsonArray> Resolve(JsonArray queries)
    {
        var result=new JsonArray();
        foreach(var batch in queries.Chunk(500))
        {
            var data=await Call("documents/resolve",new { Queries=batch });
            var rows=data["Items"]!.AsArray();
            Require(Id(data.Text("TaskId"))==task && data.Text("TargetAsId")==target && rows.Count==batch.Length,"反查的目标账套或任务不一致");
            for(int i=0;i<rows.Count;i++)
            {
                var row=rows[i]!;
                Require(row.Text("Status")=="Matched" && row.Text("BusinessType")==batch[i].Text("type") && row.Text("BusinessId")!="",
                    $"第 {result.Count+1} 项单据未唯一匹配，请核对号码、日期和编号来源");
                result.Add(Obj(new { BusinessType=row.Text("BusinessType"),BusinessId=row.Text("BusinessId") }));
            }
        }
        return result;
    }

    static JsonObject Query(JsonNode item)
    {
        var types=new[]{"voucher","journal","invoice","asset","salary"}.Where(k=>item[k]!=null).ToArray();
        Require(types.Length==1,"每项新增须指定一种业务类型");
        var kind=types[0];
        var q=item[kind]!.DeepClone().AsObject();
        if(kind=="journal" && q["number"]!=null)
        {
            var m=Regex.Match(q.Text("number"),@"^([12])-(.+)-(\d{4})(\d\d)(\d\d)-(\d+)$");
            Require(q.Count==1 && m.Success,"日记账完整序号无效");
            var g=m.Groups;
            q=Obj(new {kind=g[1].Value=="1"?"Cash":"Bank",account=g[2].Value,date=$"{g[3]}-{g[4]}-{g[5]}",line=g[6].Value,side="target"});
        }
        Require(!q.ContainsKey("type"),"单据条件中有多余字段");
        q["type"]=char.ToUpperInvariant(kind[0])+kind[1..];
        return ValidateSelector(q);
    }

    static string Owners(JsonNode row) => string.Join('\n',row["Owners"]!.AsArray()
        .Select(o=>o.Text("BusinessType")+":"+o.Text("BusinessId")).Order(StringComparer.Ordinal));

    void MergeCache(JsonObject cache,JsonArray items,Dictionary<string,JsonNode> originals)
    {
        var root=Local(cache.Text("root"),folder,true);
        var history=Path.Combine(root,"imports",importId);
        var draft=Json(Local(Path.Combine(history,"manifest.json")));
        Require(Id(draft.Text("ImportId"))==importId && Id(draft.Text("AttachmentTaskId"))==task,"所选缓存不属于本次导入");
        var map=draft["Files"]!.AsArray().Where(f=>f.Text("AttachmentKey")!="").ToLookup(f=>f.Text("AttachmentKey"),f=>f!);
        foreach(var key in cache["keys"]!.AsArray().Select(k=>k!.ToString()))
        {
            Require(map[key].Count()==1 && originals.ContainsKey(key),"缓存缺少所选附件或存在重复编号");
            var row=map[key].Single();
            Require(row.Text("Name")==originals[key].Text("Name") && Owners(row)==Owners(originals[key]),"缓存名称或归属不符");
            var path=Local(row.Text("LocalFile"),root);
            Require(new[]{Path.Combine(root,"accounts"),Path.Combine(history,"files")}.Any(dir=>
                path.StartsWith(dir+Path.DirectorySeparatorChar,StringComparison.OrdinalIgnoreCase)),"缓存引用越界");
            using var file=File.OpenRead(path);
            Require(file.Length>0 && file.Length<=128*MB && (row["SizeBytes"]==null || row["SizeBytes"]!.GetValue<long>()==file.Length)
                && (row.Text("Sha256")=="" || row.Text("Sha256").Equals(Fingerprint(file),StringComparison.OrdinalIgnoreCase)),"缓存内容已变化");
            items.Add(Obj(new {path,attachmentKey=key}));
        }
    }
    async Task Prepare(string op,JsonObject plan,JsonObject manifest,HashSet<string> eligible,JsonObject result)
    {
        var files=manifest["Files"]!.DeepClone().AsArray();
        var originals=files.ToDictionary(v=>v.Text("AttachmentKey"),v=>v!);
        var items=plan["items"]?.DeepClone().AsArray()??new();
        if(plan["Files"] is JsonArray imported)
        {
            Require(imported.Count==files.Count && imported.Select(r=>r.Text("AttachmentKey")).ToHashSet().SetEquals(originals.Keys),
                "原清单不允许删除或替换条目，新增请使用 items");
            foreach(var line in imported)
            {
                var old=originals[line.Text("AttachmentKey")];
                var copy=line!.DeepClone().AsObject();
                copy.Remove("LocalFile");
                Require(JsonNode.DeepEquals(old,copy),"不允许修改原件名称、内容或归属");
                if(line.Text("LocalFile")!="") items.Add(Obj(new {attachmentKey=line.Text("AttachmentKey"),path=line.Text("LocalFile")}));
            }
        }
        if(plan["cache"] is JsonObject cache) MergeCache(cache,items,originals);
        Require(items.Count is >0 and <=100000,"请选择要补传或新增的文件");
        var queries=new JsonArray();
        foreach(var item in items)
            if(item.Text("attachmentKey")=="") queries.Add(Query(item!));
        Require(queries.Count<=500,"单次新增不超过 500 件");
        var resolved=await Resolve(queries);
        var rows=new List<Row>();
        var checks=new JsonArray();
        var seen=new HashSet<string>();
        int next=0;
        foreach(var entry in items)
        {
            var item=entry!.AsObject();
            var path=Local(item.Text("path"),folder);
            using var stream=File.OpenRead(path);
            Require(stream.Length>0 && stream.Length<=128*MB,"单个文件必须非空且不超过 128 MiB");
            var sha=Fingerprint(stream);
            string key=item.Text("attachmentKey"),name;
            JsonArray owners;
            bool add=key=="";
            if(!add)
            {
                Require(item.Count==2 && eligible.Contains(key) && originals.ContainsKey(key),"只允许补传可补的缺件，不可覆盖、改名或改绑");
                var old=originals[key];
                name=old.Text("Name");
                owners=old["Owners"]!.AsArray();
                if(old.Text("Sha256")!="") Require(old.Text("Sha256")==sha,"原件摘要不同，禁止替换");
                if(old["SizeBytes"]!=null) Require(old["SizeBytes"]!.GetValue<long>()==stream.Length,"原件大小不同");
                old["SizeBytes"]=stream.Length;old["Sha256"]=sha;
            }
            else
            {
                Require(item.All(p=>p.Key is "path" or "name" or "clientFileId" or "voucher" or "journal" or "invoice" or "salary" or "asset"),"新增文件包含未知字段");
                name=item["name"]==null?Path.GetFileName(path):item.Text("name");
                owners=new JsonArray(resolved[next]!.DeepClone());
                key=item.Text("clientFileId");
                if(key=="") key=Hash(new JsonArray(importId,name,sha,owners.DeepClone()).ToJsonString());
                Key(key);
                var check=queries[next++]!.DeepClone();
                check["clientFileId"]=key;checks.Add(check);
                files.Add(Obj(new {ClientFileId=key,Name=name,Owners=owners,SizeBytes=stream.Length,Sha256=sha}));
            }
            Require(seen.Add(key) && (!add || !originals.ContainsKey(key)),"本批存在重复附件");
            Require(Key(name,260).IndexOfAny(Path.GetInvalidFileNameChars())<0 && name is not ("." or "..") &&
                Regex.IsMatch(Path.GetExtension(name),@"^(|\.[\w-]{1,24})$"),"附件名称或扩展名无效");
            rows.Add(new(add?"Add":"Supplement",key,name,path,sha,stream.Length,owners));
        }
        Require(files.Count<=100000 && next<=500,"清单上限 10 万件，单次新增不超过 500 件");
        var proposal=Obj(new { PreviousRoundNo=Num(manifest,"RoundNo"),ManifestRevision=Num(manifest,"ManifestRevision"),Total=files.Count,Files=files });
        if(next>0) proposal["DocumentChecks"]=checks;
        var diff=await Call("manifest/compare",proposal);
        var changes=diff["Items"]!.AsArray();
        Require(Num(diff,"Blocked")==0 && Num(diff,"EffectiveTotal")==files.Count && Num(diff,"Add")==next,
            "服务端发现重复、删除、覆盖或归属冲突，请重新核对清单");
        var lookup=changes.Where(x=>x.Text("Action") is "Supplement" or "Add")
            .ToDictionary(x=>(x.Text("Action"),x.Text(x.Text("Action")=="Add"?"ClientFileId":"AttachmentKey")),x=>x.Text("AttachmentKey"));
        foreach(var row in rows) {
            Require(lookup.TryGetValue((row.Action,row.Id),out var assigned),"服务端未允许所选变更");
            row.Key=Key(assigned!);
        }
        Require(rows.Select(r=>r.Key).Distinct().Count()==rows.Count && Num(diff,"UploadCount")>=rows.Count,"补传范围异常");
        string token=diff.Text("ComparisonToken");
        Require(IsHash(token),"服务端没有返回有效预览标识");
        proposal["ComparisonToken"]=token;
        var selected=rows.Select(r=>new {action=r.Action,key=r.Key,name=r.Name,path=r.Path,owners=r.Owners,sha=r.Sha,size=r.Size}).ToArray();
        var review=Hash(Obj(new {env,user,product,importId,task,target,token,selected}).ToJsonString());
        result["review"]=review; result["selected"]=rows.Count;result["add"]=next;
        result["remaining"]=Num(diff,"UploadCount")-rows.Count;
        result["changes"]=JsonSerializer.SerializeToNode(selected);
        if(op!="apply") return;
        Require(request.Text("review")==review,"预览已失效，请重新核对文件、单据和账套");
        await Apply(proposal,rows,result);
    }
}
