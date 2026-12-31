using System.Net;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using static Checks;

// Existing-import maintenance is intentionally independent of financial upload and initial migration.
sealed partial class RetryService
{
    static readonly string[] Products = ["acc","aa","pro","proaa"];
    readonly HttpClient http;
    readonly JsonObject request;
    readonly string env, user, storage;
    readonly string host;
    string product, importId, task="", target="", session="", folder="";
    public string RequestId { get; private set; } = "";
    string Root => $"{host}/products/{product}/api/attachment-migration/v1/internal/retry/imports/{importId}/";
    const long MB=1024*1024;

    public RetryService(JsonObject input,HttpClient client,string directory)
    {
        request=input;
        http=client;
        env=input.Text("environment");
        Require(env is "Dev2" or "Pro","请选择 Dev2 或 Pro");
        host=env=="Pro"?"https://accimport-attachment-migration.ningmengyun.com":"https://accimport-attachment-migration-test.ningmengyun.com";
        user=Key(input.Text("user"));
        storage=Path.Combine(directory,"attachment-retry",env,Hash(user));
        product=input.Text("product");
        importId=input.Text("importId");
    }
    static JsonObject Obj(object o) => JsonSerializer.SerializeToNode(o)!.AsObject();
    static string Id(string text)
    {
        Require(Guid.TryParse(text,out var id) && id!=Guid.Empty,"请核对导入、任务或请求 ID");
        return id.ToString();
    }
    static int Num(JsonNode? data,string name) => data?[name]?.GetValue<int>() ?? -1;
    static bool Yes(JsonNode? data,string name) => data?[name]?.GetValue<bool>()==true;
    static string Local(string path,string parent="",bool dir=false)
    {
        Require(path.Trim().Length>0 && (Path.IsPathFullyQualified(path) || parent!=""),"请使用本机绝对路径或计划文件的相对路径");
        var full=parent==""?Path.GetFullPath(path):Path.GetFullPath(path,parent);
        Require(!full.StartsWith(@"\\") && !full[2..].Contains(':') && (dir?Directory.Exists(full):File.Exists(full)),"文件或目录不存在，或不是本地路径");
        for(string? p=full;p!=null;p=Path.GetDirectoryName(p))
            Require(!File.GetAttributes(p).HasFlag(FileAttributes.ReparsePoint),"不允许链接或目录跳转");
        return full;
    }
    sealed class NotFound : Exception {}
    async Task<JsonNode> Call(string route,object? body=null,bool authorized=false,bool probe=false)
    {
        using var msg=new HttpRequestMessage(body==null?HttpMethod.Get:body is byte[]?HttpMethod.Put:HttpMethod.Post,Root+route);
        if(authorized) msg.Headers.Add("X-Attachment-Session",Key(session));
        if(body is byte[] bytes) {
            msg.Content=new ByteArrayContent(bytes);
            msg.Content.Headers.ContentType=new("application/zip");
        } else if(body!=null) {
            var encoded=JsonSerializer.SerializeToUtf8Bytes(body);
            Require(encoded.Length<=32*MB,"清单超过 32 MiB，不能截断提交");
            msg.Content=new ByteArrayContent(encoded);
            msg.Content.Headers.ContentType=new("application/json");
        }
        using var resp=await http.SendAsync(msg);
        if(body is byte[] && ((int)resp.StatusCode>=500 || (int)resp.StatusCode==408))
            throw new HttpRequestException("附件上传回执未知");
        if(body is byte[] && (int)resp.StatusCode is >=400 and <500)
            throw new InvalidDataException($"附件上传被拒绝（HTTP {(int)resp.StatusCode}），请核对权限及原请求");
        if(resp.StatusCode is HttpStatusCode.Unauthorized or HttpStatusCode.Forbidden)
            throw new InvalidDataException("请核对当前操作员登录状态及内部补传权限");
        var reply=JsonNode.Parse(await resp.Content.ReadAsByteArrayAsync());
        var reason=reply.Text("Message");
        if(probe && resp.StatusCode==HttpStatusCode.BadRequest && reason=="ImportNotFound" && reply.Text("Code")=="InvalidRequest") throw new NotFound();
        if((int)resp.StatusCode!=(body is byte[]?202:200) || reply.Text("Code") is not ("Ok" or "Success" or "Accepted" or "0"))
            throw new InvalidDataException(reason switch {
                "AmbiguousDocument" or "AmbiguousAccountingDocument"=>"匹配多张单据，请补全条件或指定来源/记账端",
                "DocumentNotFound" or "DocumentOwnerMismatch"=>"未找到本次导入对应的有效单据",
                "ComparisonChanged"=>"清单已变化，请重新预览",
                _=>$"{product} 补传接口未确认操作（HTTP {(int)resp.StatusCode}），请核对权限及原任务状态"});
        return reply!["Data"]?.DeepClone() ?? new JsonObject();
    }
    async Task Detect()
    {
        importId=Id(importId);
        Require(product=="" || Products.Contains(product),"产品类型无效");
        string match="";
        foreach(var p in product==""?Products:new[]{product})
        {
            product=p;
            JsonNode page;
            try { page=await Call("manifest?pageSize=1",probe:true); }
            catch(NotFound) {continue;}
            Require(match=="","多个产品命中，请明确选择产品");
            Require(Num(page,"Total")>=0 && Num(page,"RoundNo")>0 && Num(page,"TargetAsId")>0 &&
                page["Files"]!.AsArray().Count==Math.Min(1,Num(page,"Total")),"无法确认清单身份");
            match=p;task=Id(page.Text("TaskId"));target=page.Text("TargetAsId");
        }
        Require(match!="","未找到该环境和产品下的原附件任务");
        product=match;
    }
    async Task<JsonObject> Pages(string route)
    {
        bool docs=route=="documents";
        string field=route=="manifest"?"Files":"Items", suffix="";
        JsonObject? first=null;
        var all=new JsonArray();
        var seen=new HashSet<string>();
        for(int n=0;n<401;n++)
        {
            var page=(await Call(route+"?pageSize=500"+suffix)).AsObject();
            first??=page;
            foreach(var k in new[]{"TaskId","RoundNo","Total","Version","TargetAsId","ManifestRevision"})
                Require(page.Text(k)==first.Text(k),"分页期间数据发生变化，请重新查询");
            if(!docs) Require(Id(page.Text("TaskId"))==task && (page["TargetAsId"]==null || page.Text("TargetAsId")==target),"任务或账套不匹配");
            var items=page[field]!.AsArray();
            foreach(var row in items) all.Add(row!.DeepClone());
            var cursor=page.Text(docs?"NextOrdinal":"NextAfterKey");
            if(cursor=="" || docs && cursor=="0")
            {
                Require(first["Total"]==null || Num(first,"Total")==all.Count,"清单不完整");
                if(!docs) Require(all.Select(v=>Key(v.Text("AttachmentKey"))).Distinct().Count()==all.Count,"附件编号重复");
                first[field]=all;
                return first;
            }
            Require(items.Count>0 && seen.Add(cursor),"分页游标无效");
            suffix=docs?"&afterOrdinal=":"&afterKey=";
            suffix+=Uri.EscapeDataString(cursor);
            if(route is "files" or "manifest") suffix+="&roundNo="+Num(first,"RoundNo");
        }
        throw new InvalidDataException("清单分页超过上限");
    }
    async Task<JsonObject> Find()
    {
        var records=new JsonArray();
        var match=request.Text("match").Trim();
        var root=request.Text("root");
        if(root!="")
        {
            string dir=Local(Path.Combine(Local(root,dir:true),"ImportResults"),dir:true);
            foreach(var file in Directory.EnumerateFiles(dir,"*.txt"))
            {
                try {
                    var data=Json(Local(file))["Data"];
                    if(data==null || !Guid.TryParse(data.Text("Id"),out _)) continue;
                    if(match!="" && !data.Text("AsName").Contains(match,StringComparison.OrdinalIgnoreCase) &&
                       data.Text("AsId")!=match && !string.Equals(data.Text("Id"),match,StringComparison.OrdinalIgnoreCase)) continue;
                    records.Add(Obj(new {importId=data.Text("Id"),name=data.Text("AsName"),asId=data.Text("AsId"),time=data.Text("ImportStartTime")}));
                } catch(Exception e) when(e is JsonException or IOException or InvalidDataException or InvalidOperationException) {continue;}
            }
        }
        else
        {
            if(product=="") product="pro";
            var idx=Array.IndexOf(Products,product);
            Require(idx>=0,"产品类型无效");
            string prefix=(env=="Dev2"?new[]{"accimportertest2","aaimportertest2","proimportertest2","aaproimportertest2"}:
                new[]{"daozhangapi","aadaozhangapi","prodaozhangapi","aaprodaozhangapi"})[idx];
            for(int page=1;page<=100;page++)
            {
                var url=$"https://{prefix}.ningmengyun.com/api/accimport/GetImportInfoForImportTool?PageNumber={page}&PageSize=100";
                using var msg=new HttpRequestMessage(HttpMethod.Get,url);
                msg.Headers.Authorization=new("Bearer",request.Text("auth"));
                using var resp=await http.SendAsync(msg);
                Require(resp.IsSuccessStatusCode,"当前账号导入历史查询失败");
                var data=JsonNode.Parse(await resp.Content.ReadAsByteArrayAsync())?["Data"];
                Require(data?["Data"] is JsonArray && Num(data,"Count")>=0,"未能读取导入历史");
                foreach(var row in data!["Data"]!.AsArray())
                {
                    if(!Guid.TryParse(row.Text("Id"),out _)) continue;
                    string name=row.Text("AS_Name"), book=row.Text("AppAsId");
                    if(match!="" && !name.Contains(match,StringComparison.OrdinalIgnoreCase) && book!=match &&
                        !string.Equals(row.Text("Id"),match,StringComparison.OrdinalIgnoreCase)) continue;
                    records.Add(Obj(new {importId=row.Text("Id"),name,asId=book,time=row.Text("ImportStartTime"),product}));
                }
                if(page*100>=Num(data,"Count")) break;
            }
        }
        return Obj(new {records,product});
    }

    public async Task<JsonObject> Run()
    {
        string op=request.Text("op");
        if(op=="find") return await Find();
        JsonObject plan=request["planData"]?.AsObject() ?? new();
        if(request.Text("plan")!="")
        {
            var path=Local(request.Text("plan"));
            folder=Path.GetDirectoryName(path)!;
            plan=Json(path).AsObject();
        }
        Require(plan.All(p=>p.Key is "env" or "environment" or "product" or "importId" or "taskId" or "asId" or "result"
            or "items" or "cache" or "Files" or "round" or "revision" or "total" or "eligible" or "state" or "capacityStopped" or "requests"),
            "计划含有不支持的字段，请核对导入记录与变更内容");
        if(plan.Text("importId")!="") {
            Require(importId=="" || Id(importId)==Id(plan.Text("importId")),"计划与当前导入 ID 不一致");
            importId=plan.Text("importId");
        }
        if(plan.Text("product")!="") {
            Require(product=="" || product==plan.Text("product"),"计划与所选产品不一致");
            product=plan.Text("product");
        }
        foreach(var name in new[]{"env","environment"})
            Require(plan[name]==null || plan.Text(name)==env || plan.Text(name)==(env=="Pro"?"prod":"test"),"计划环境不匹配");
        await Detect();
        Require((plan["taskId"]==null || Id(plan.Text("taskId"))==task) && (plan["asId"]==null || plan.Text("asId")==target),"计划目标不匹配");
        if(plan["result"]!=null) {
            var local=Json(Local(plan.Text("result"),folder))["Data"];
            Require(Id(local.Text("Id"))==importId && local.Text("AsId")==target,"导入结果与当前目标不一致");
        }
        var response=Obj(new {environment=env,product,importId,taskId=task,asId=target});
        if(op=="detect") return response;
        if(op=="status") {
            RequestId=Id(request.Text("requestId"));
            await Status(response);return response;
        }
        if(op=="documents") {
            if(request["query"] is JsonObject query) response["items"]=await Resolve(new JsonArray(ValidateSelector(query.DeepClone().AsObject())));
            else response["items"]=(await Pages("documents"))["Items"]!.DeepClone();
            return response;
        }
        var manifest=await Pages("manifest");
        var missing=await Pages("files");
        Require(Num(manifest,"RoundNo")==Num(missing,"RoundNo") && Num(manifest,"ManifestRevision")==Num(missing,"ManifestRevision")
            && Num(manifest,"RoundNo")>0 && Num(manifest,"ManifestRevision")>0,"清单轮次不匹配");
        Require((plan["round"]==null || Num(plan,"round")==Num(manifest,"RoundNo")) &&
            (plan["revision"]==null || Num(plan,"revision")==Num(manifest,"ManifestRevision")),"原清单已过期，请重新导出");
        var files=manifest["Files"]!.AsArray();
        var eligible=missing["Items"]!.AsArray().Where(v=>Yes(v,"Eligible") && v.Text("Disposition")=="Missing")
            .Select(v=>v.Text("AttachmentKey")).ToHashSet();
        response["round"]=Num(manifest,"RoundNo");
        response["revision"]=Num(manifest,"ManifestRevision");
        response["total"]=files.Count;response["eligible"]=eligible.Count;
        response["state"]=missing.Text("State");response["capacityStopped"]=Yes(missing,"CapacityStopped");
        if(op is "inspect" or "export") {
            response["Files"]=files.DeepClone();
            if(op=="inspect") response["outstanding"]=missing["Items"]!.DeepClone();
            if(Directory.Exists(storage))
                response["requests"]=JsonSerializer.SerializeToNode(Directory.EnumerateFiles(storage,importId+"-*.json")
                    .OrderByDescending(File.GetLastWriteTimeUtc).Take(50).Select(p=>Path.GetFileNameWithoutExtension(p)[37..]));
            return response;
        }
        Require(op is "preview" or "apply","不支持的附件操作");
        Require(missing.Text("State")=="Closed" && missing["CapacityStopped"]?.GetValue<bool>()==false,"原轮次未关闭或容量受限");
        await Prepare(op,plan,manifest,eligible,response);
        return response;
    }
}
