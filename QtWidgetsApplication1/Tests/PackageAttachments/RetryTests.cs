using System.IO.Compression;
using System.Net;
using System.Text.Json;
using System.Text.Json.Nodes;
using static Checks;

// No socket handler is constructed. The production planner and transfer run against in-memory replies.
sealed class RetryTests : HttpMessageHandler
{
    string Import="00000000-0000-4000-8000-000000000001";
    string TaskId="00000000-0000-4000-8000-000000000002";
    bool localCache;
    static readonly object[] Owners=[new {BusinessType="Voucher",BusinessId="v1"}];
    JsonArray files=JsonSerializer.SerializeToNode(new[]{new {AttachmentKey="old",Name="原件.pdf",Owners}})!.AsArray();
    bool closed,blocked,ambiguous;
    int opened,uploads,detected;
    string request="";
    JsonArray? members;
    static void Assert(bool condition) {if(!condition) throw new Exception("Unexpected retry result");}
    protected override async Task<HttpResponseMessage> SendAsync(HttpRequestMessage msg,CancellationToken ct)
    {
        string path=msg.RequestUri!.AbsolutePath;
        var route=path.Split(Import+"/").Last();
        var method=msg.Method;
        int round=closed?2:1;
        HttpResponseMessage Reply(object value) => new(method==HttpMethod.Put?HttpStatusCode.Accepted:HttpStatusCode.OK){
            Content=new StringContent(JsonSerializer.Serialize(new {Code="Ok",Data=value}))};
        if(path.Contains("GetImportInfoForImportTool")) return Reply(new {Data=new[]{new {Id=Import,AS_Name="sample",AppAsId=42}},Count=1});
        if(msg.RequestUri.Query=="?pageSize=1") detected++;
        if(!path.Contains("/products/pro/")) return new(HttpStatusCode.BadRequest){
            Content=new StringContent("""{"Code":"InvalidRequest","Message":"ImportNotFound"}""")};
        Assert(msg.RequestUri.Host.EndsWith("-test.ningmengyun.com"));
        if(route=="manifest") return Reply(new {TaskId,TargetAsId=42,RoundNo=round,ManifestRevision=round,
            Total=files.Count,Files=files.Take(msg.RequestUri.Query=="?pageSize=1"?1:files.Count)});
        if(localCache && route=="files") return Reply(new {TaskId,RoundNo=1,ManifestRevision=1,State="Closed",CapacityStopped=false,
            Total=files.Count,Items=files.Select(v=>new {AttachmentKey=v.Text("AttachmentKey"),Eligible=true,Disposition="Missing"})});
        if(localCache && route=="manifest/compare") {
            var selected=JsonNode.Parse(await msg.Content!.ReadAsStringAsync(ct))!["Files"]!.AsArray();
            Assert(selected.All(f=>IsHash(f.Text("Sha256")) && f!["SizeBytes"]!.GetValue<long>()>0));
            return Reply(new {Blocked=0,EffectiveTotal=files.Count,Add=0,UploadCount=files.Count,ComparisonToken=Hash("local"),
                Items=files.Select(v=>new {AttachmentKey=v.Text("AttachmentKey"),Action="Supplement"})});
        }
        if(localCache) throw new Exception("Unexpected request in read-only preview");
        if(route=="files") return Reply(new {TaskId,RoundNo=round,ManifestRevision=round,State="Closed",CapacityStopped=false,
            Total=closed?0:1,Items=closed?Array.Empty<object>():new object[]{new {AttachmentKey="old",Eligible=true,Disposition="Missing"}}});
        if(route=="documents") return Reply(new {Items=Owners,NextOrdinal=0});
        if(route=="documents/resolve") return Reply(new {TaskId,TargetAsId=42,Items=new[]{new {BusinessType="Voucher",
            BusinessId="v1",Status=ambiguous?"AmbiguousDocument":"Matched"}}});
        if(method==HttpMethod.Put) {
            uploads++;
            using var zip=new ZipArchive(await msg.Content!.ReadAsStreamAsync(ct));
            Assert(zip.Entries.Count==2 && zip.Entries.All(e=>e.Length>0));
            // Response lost after the service received the entire batch.
            throw new HttpRequestException("simulated lost reply");
        }
        var body=msg.Content==null?null:JsonNode.Parse(await msg.Content.ReadAsStringAsync(ct));
        if(route=="manifest/compare") {
            var proposed=body!["Files"]!.AsArray();
            Assert(proposed[0].Text("AttachmentKey")=="old");
            return Reply(new {Blocked=blocked?1:0,EffectiveTotal=proposed.Count,Add=proposed.Count-1,UploadCount=proposed.Count,
                ComparisonToken=Hash("comparison"),Items=proposed.Select((v,i)=>new {AttachmentKey=i==0?"old":"new",
                    Action=i==0?"Supplement":"Add",ClientFileId=v.Text("ClientFileId")})});
        }
        if(route.StartsWith("requests/") && !route.Contains("/rounds/")) {
            if(method==HttpMethod.Post) {
                opened++;request=route.Split('/')[1];
                Assert(body.Text("ComparisonToken")==Hash("comparison"));
                files=body!["Files"]!.DeepClone().AsArray();
                files[1]!["AttachmentKey"]="new";
                return Reply(new {RoundNo=2,Session=new {SessionToken="fake"}});
            }
            return Reply(new {TaskId,RequestId=request,RoundNo=2,Total=files.Count,State="Closed",
                TaskResult=new {RoundNo=2,ResultConfirmed=true,AccountingMode="Real"},
                Items=files.Select(v=>new {AttachmentKey=v.Text("AttachmentKey"),Disposition="Accepted",
                    ArchiveStage="Archived",Targets=new[]{new {Stage="Succeeded"}}})});
        }
        Assert(msg.Headers.Contains("X-Attachment-Session"));
        if(route.EndsWith("/renew")) return Reply(new {});
        if(route.EndsWith("/check")) {
            members=body!["Members"]!.AsArray();
            return Reply(members.Select(v=>new {AttachmentKey=v.Text("AttachmentKey"),Eligible=true}));
        }
        if(route.EndsWith("/attempts")) return Reply(new {AttemptId=Guid.NewGuid(),BatchReceived=false});
        if(method==HttpMethod.Get && route.Contains("/batches/")) return Reply(new {BatchReceived=true,
            InternalCounts=new {AcceptedCount=2,ActualEntryCount=2,SkippedCount=0,ExtraEntryCount=0}});
        if(route.EndsWith("/close")) {closed=true;return Reply(new {});}
        throw new Exception("Unknown route "+route);
    }
    public static async Task Cache(string manifest,string dir)
    {
        var data=Json(manifest);
        var root=new FileInfo(manifest).Directory!.Parent!.Parent!.FullName;
        var files=data["Files"]!.AsArray();
        foreach(var f in files) f!.AsObject().Remove("LocalFile");
        var mock=new RetryTests {localCache=true,Import=data.Text("ImportId"),TaskId=data.Text("AttachmentTaskId"),files=files};
        using var client=new HttpClient(mock);
        var req=JsonSerializer.SerializeToNode(new {user="1",environment="Dev2",importId=mock.Import,op="preview",
            planData=new {cache=new {root,keys=files.Select(f=>f.Text("AttachmentKey"))}}})!.AsObject();
        var preview=await new RetryService(req,client,dir).Run();
        Assert(preview.Text("selected")==files.Count.ToString() && mock.uploads==0 && mock.opened==0);
        Console.WriteLine($"PASS offline cache preview: {files.Count} matched, 0 sent");
    }

    public static async Task Run(string dir)
    {
        var mock=new RetryTests();
        var Import=mock.Import;
        using var client=new HttpClient(mock);
        var path=Path.Combine(dir,"plan.json");
        var first=Path.Combine(dir,"原件.pdf");
        var second=Path.Combine(dir,"新增.pdf");
        File.WriteAllText(first,"sample-1");File.WriteAllText(second,"sample-2");
        File.WriteAllText(path,JsonSerializer.Serialize(new {env="test",importId=Import,asId=42,items=new object[]{
            new {path="原件.pdf",attachmentKey="old"},new {path="新增.pdf",voucher=new {date="2025-01-31",group="记",number="003"}}}}));
        Task<JsonObject> RunOp(string op,string review="",string plan="") {
            var req=JsonSerializer.SerializeToNode(new {user="1",environment="Dev2",importId=Import,op,review,
                match="42",requestId=mock.request,plan=op is "preview" or "apply"?plan==""?path:plan:""})!.AsObject();
            return new RetryService(req,client,dir).Run();
        }
        async Task Reject(string op,string review="",string plan="") {
            try {await RunOp(op,review,plan);} catch(InvalidDataException){return;}
            throw new Exception("Expected rejection: "+op);
        }
        Assert((await RunOp("find"))["records"]!.AsArray().Count==1);
        Assert((await RunOp("detect")).Text("asId")=="42" && mock.detected==4);
        Assert((await RunOp("inspect")).Text("eligible")=="1");
        Assert((await RunOp("documents"))["items"]!.AsArray().Count==1);
        var export=await RunOp("export");
        var file=Path.Combine(dir,"manifest.json");
        export["Files"]![0]!["LocalFile"]=first;
        File.WriteAllText(file,export.ToJsonString());
        Assert((await RunOp("preview",plan:file)).Text("selected")=="1");
        export["Files"]![0]!["Name"]="改名.pdf";
        File.WriteAllText(file,export.ToJsonString());
        await Reject("preview",plan:file);
        mock.ambiguous=true;await Reject("preview");mock.ambiguous=false;
        mock.blocked=true;await Reject("preview");mock.blocked=false;
        var preview=await RunOp("preview");
        Assert(preview.Text("selected")=="2" && preview.Text("add")=="1");
        string review=preview.Text("review");
        await Reject("apply","wrong");
        File.WriteAllText(second,"changed");
        await Reject("apply",review);
        File.WriteAllText(second,"sample-2");
        Assert(mock.opened==0 && mock.uploads==0);
        var result=await RunOp("apply",review);
        Assert(result["verifiedAll"]!.GetValue<bool>() && result.Text("verified")=="2");
        Assert((await RunOp("status")).Text("remaining")=="0");
        await Reject("apply",review);
        Assert(mock.uploads==1 && mock.opened==1);
        Console.WriteLine("PASS offline retry: lookup, target, export, conflict, changed file, add + supplement, lost reply, receipt, final verification, replay protection");
    }
}
