using System.IO.Compression;
using System.Text.Json;
using System.Text.Json.Nodes;
using static Checks;

// No socket handler or credentials. All requests, including binary content, terminate here.
sealed class MockServer(Job job,Cache cache):HttpMessageHandler
{
    public int Uploads, Pages, Received;
    public bool Interrupt=true, Reject;
    public int PendingReads,Declarations;
    Guid lastRead;
    Guid batch,attempt;
    JsonArray members=new();
    readonly Dictionary<string,JsonArray> published=new();
    static string Canonical(JsonNode? v) => v switch {
        JsonObject o => "{"+string.Join(",",o.OrderBy(p=>p.Key,StringComparer.Ordinal).Select(p=>"\""+p.Key+"\":"+Canonical(p.Value)))+"}",
        JsonArray a=>"["+string.Join(",",a.Select(Canonical))+"]",
        JsonValue j when j.TryGetValue<string>(out var s) => "\""+s.Replace("\\","\\\\").Replace("\"","\\\"")+"\"",
        _=>v?.ToJsonString()??"null" };
    protected override async Task<HttpResponseMessage> SendAsync(HttpRequestMessage req,CancellationToken token)
    {
        var path=req.RequestUri!.AbsolutePath;
        var bytes=req.Content==null?Array.Empty<byte>():await req.Content.ReadAsByteArrayAsync(token);
        var session=new {TaskId=job.Id,RoundNo=1,SessionToken="mock"};
        HttpResponseMessage Reply(object data) => new(System.Net.HttpStatusCode.OK) {
            Content=new StringContent(JsonSerializer.Serialize(new {Code="Ok",Data=data})) };
        if (path.EndsWith("/content"))
        {
            Require(path.EndsWith("/"+attempt+"/content"),"attempt");
            using var zip=new ZipArchive(new MemoryStream(bytes));
            Require(zip.Entries.Count==members.Count,"members");
            foreach(var v in members)
            {
                using var s=zip.GetEntry(v.Text("EntryPath"))!.Open();
                Require(Fingerprint(s)==v.Text("Sha256"),"bytes");
            }
            Uploads++;
            return new(Uploads==1 ? System.Net.HttpStatusCode.BadGateway : System.Net.HttpStatusCode.Accepted);
        }
        if(req.Method==HttpMethod.Get)
        {
            Require(path.EndsWith("/"+batch),"receipt");
            if(lastRead!=batch && !Reject) {
                lastRead=batch;
                PendingReads++;
                return Reply(new {BatchId=batch,BatchReceived=true,Members=members.Select((x,i)=>new {
                    AttachmentKey=x.Text("AttachmentKey"),State=i==0?"Pending":"Accepted"})});
            }
            Received+=members.Count;
            return Reply(new {BatchId=batch,BatchReceived=true,Members=members.Select(x=>new {
                AttachmentKey=x.Text("AttachmentKey"),State=Reject?"Rejected":"Accepted"})});
        }
        var data=JsonNode.Parse(bytes)!.AsObject();
        if(path.EndsWith("/tasks"))
        {
            Require(data.Text("TaskId")==job.Id.ToString() && data.Text("SourceAccountKey")==cache.Account &&
                data.Text("RequestId")==job.Create.ToString(),"registration");
            return Reply(session);
        }
        Require(path.Contains("/"+job.Id+"/rounds/1/"),"task/round");
        var kind=path.Contains("/manifest/")?"manifest":"reports";
        var group=kind+data.Text("Revision");
        if(path.Contains("/pages/"))
        {
            var hash=data.Text("Digest");data.Remove("Digest");
            Require(hash==Hash(Canonical(data)),"page digest");
            if(path.EndsWith("/1")) published[group]=new();
            foreach(var f in data["Files"]!.AsArray())
            {
                if(kind=="manifest") Require(f.Text("ContentKind")==cache.Files[published[group].Count].ContentKind,"published type");
                published[group].Add(f!.DeepClone());
            }
            Pages++;return Reply(new {Persisted=true});
        }
        if(path.EndsWith("/commit"))
        {
            Require(data.Text("Digest")==Hash(Canonical(published[group])) && published[group].Count==cache.Files.Count,"commit");
            if(group=="reports2") Require(published[group].Count(f=>f.Text("ClientUploadState")=="ReceiptAccepted")==cache.Available.Count(),"final report");
            return Reply(new {ManifestAccepted=true,ReportAccepted=true});
        }
        if(path.EndsWith("/attempts"))
        {
            if(Interrupt){Interrupt=false;throw new HttpRequestException("simulated disconnect");}
            Declarations++;
            batch=Guid.Parse(path.Split('/')[^2]);attempt=Guid.NewGuid();members=data["Members"]!.AsArray();
            Require(members.Count is >0 and <=16,"batch size");
            return Reply(new {BatchId=batch,AttemptId=attempt,BatchReceived=false,Generation=1});
        }
        Require(path.EndsWith("/ready")||path.EndsWith("/close")||path.EndsWith("/renew"),"unexpected request");
        return Reply(session);
    }
}

class OfflineTests
{
    static void CheckInvalidInputs(string directory)
    {
        var task=Guid.NewGuid();
        var history=Guid.NewGuid();
        var root=Directory.CreateDirectory(Path.Combine(directory,"cache")).FullName;
        var path=Path.Combine(directory,"test-account.zip");
        using(var zip=ZipFile.Open(path,ZipArchiveMode.Create))
        using(var data=zip.CreateEntry("AccountSet.json").Open())
            JsonSerializer.Serialize(data,new {ImportAttachments=true,AttachmentTaskId=task,SoftwareID=1,
                AttachmentSourceAccountKey="book",AttachmentDiscoveryState="Complete",AttachmentCount=1,
                GLVoucherList=new[]{new {VchIdentifier="voucher"}}});
        var dir=Directory.CreateDirectory(Path.Combine(root,"imports",history.ToString()));
        void Write(Guid id,string owner,string local)
        {
            File.WriteAllBytes(Path.Combine(dir.FullName,"manifest.json"),JsonSerializer.SerializeToUtf8Bytes(
                new {ImportId=history,AttachmentTaskId=id,Files=new[]{new {AttachmentKey="key",Name="sample.pdf",
                    Owners=new[]{new {BusinessType="Voucher",BusinessId=owner}},LocalFile=local}}}));
        }
        void Refuses()
        {
            try { _=new Cache(path,root); throw new Exception("malformed ownership accepted"); }
            catch(InvalidDataException) {}
        }
        Write(Guid.NewGuid(),"voucher",""); Refuses();
        Write(task,"wrong",""); Refuses();
        Write(task,"voucher","../outside"); Refuses();
        Write(task,"voucher","");
        var empty=new Cache(path,root);
        Require(!empty.CanSubmit(false) && !empty.CanSubmit(true),"allow-partial must not ignore an empty cache");
    }

    static async Task Main(string[] args)
    {
        var temp=Directory.CreateTempSubdirectory("lemon-attachment-test");
        try
        {
            if(args.FirstOrDefault()=="--retry") {await RetryTests.Run(temp.FullName);if(args.Length>1) await RetryTests.Cache(args[1],temp.FullName);return;}
            CheckInvalidInputs(temp.FullName);
            string input=args[0],root=args[1];
            var cache=new Cache(input,root);
            int count=int.Parse(args[2]);
            try { _=new Cache(input,"//invalid.invalid/share"); throw new Exception("UNC accepted"); }
            catch(InvalidDataException) {}
            var pending=new Job {Step=3};
            async Task Finance(bool rejected)
            {
                using var mock=new HttpClient(new MockServer(pending,cache)){BaseAddress=new Uri("https://invalid.invalid/")};
                var test=new Transfer(cache,pending,mock,()=>{},temp.FullName);
                try {await test.Run(()=>(string.Empty,rejected));throw new Exception("unexpected success");}
                catch(InvalidDataException ex) when(ex.Message.Contains("财务")) {}
                pending=JsonSerializer.Deserialize<Job>(JsonSerializer.Serialize(pending))!;
            }
            await Finance(true);
            Require(!pending.FinancePending,"known rejection must allow retry");
            await Finance(false);
            Require(pending.FinancePending,"lost financial reply must block retry");
            await Finance(true);
            Require(pending.FinancePending,"unknown result cannot be submitted twice");
            Require(Cache.Kind("","")== "Original" && Cache.Kind("","ApiDerivedWorkbook","")=="ApiDerivedWorkbook"
                && Cache.Kind("","","ApiDerivedWorkbook")=="ApiDerivedWorkbook","legacy/history/cache kind");
            try {Cache.Kind("Original","ApiDerivedWorkbook");throw new Exception("conflict accepted");}
            catch(InvalidDataException) {}
            if(args.Length>3) {
                var history=Json(args[3]);
                var t=history.Text("AttachmentTaskId");
                Require(!File.Exists(Path.Combine(root,"tasks",t,"task.json")) &&
                    !File.Exists(Path.Combine(root,"tasks","done-"+t,"task.json")),"history-only fixture");
                var fields=history["Files"]!.AsArray().ToDictionary(r=>r.Text("AttachmentKey"));
                Require(fields.Count==count && cache.Files.All(f=>f.ContentKind==fields[f.AttachmentKey].Text("ContentKind")
                    && f.Sha256==fields[f.AttachmentKey].Text("Sha256")),"history type and hash");
                Console.WriteLine("History-only workbooks: "+cache.Files.Count(f=>f.ContentKind=="ApiDerivedWorkbook"));
            }
            Require(cache.Available.Count()==count && count>0,"expected count");
            Require(cache.CanSubmit(false)==!cache.Partial && cache.CanSubmit(true),"partial opt-in");
            var job=new Job();
            var server=new MockServer(job,cache);
            string staged=Path.Combine(temp.FullName,"test.zip");
            Program.Prepare(input,staged,cache,job.Id);
            using(var zip=ZipFile.OpenRead(staged))
            using(var entry=zip.GetEntry("AccountSet.json")!.Open())
                Require(JsonNode.Parse(entry)!.Text("AttachmentTaskId")==job.Id.ToString(),"task identity");
            Require(cache.TaskId!=job.Id.ToString(),"new job");
            int financial=0;
            async Task Run(int seconds=180)
            {
                using var client=new HttpClient(server,false){BaseAddress=new Uri("https://invalid.invalid/")};
                var transfer=new Transfer(cache,job,client,()=>{},temp.FullName,seconds);
                await transfer.Run(()=>{financial++;return (Guid.NewGuid().ToString(),false);});
            }
            try {await Run();throw new Exception("no disconnect");} catch(HttpRequestException) {}
            Require(job.Step==3 && job.ImportId!="","persist acceptance");
            try {await Run(0);throw new Exception("expected timeout");}
            catch(InvalidDataException ex) when(ex.Message.Contains("回执未确认")) {}
            job=JsonSerializer.Deserialize<Job>(JsonSerializer.Serialize(job))!;
            Require(job.WaitingBatch!=null && job.WaitingNumber==1 && job.PendingMembers==1 && server.Uploads==1,"pending checkpoint");
            if(count>16)
            {
                try {await Run(0);throw new Exception("expected second batch timeout");}
                catch(InvalidDataException ex) when(ex.Message.Contains("回执未确认")) {}
                job=JsonSerializer.Deserialize<Job>(JsonSerializer.Serialize(job))!;
                Require(job.Attempts.Count==1 && job.WaitingNumber==2 && server.Uploads==2 && financial==1,"second batch checkpoint");
            }
            await Run();
            await Run();
            Require(server.PendingReads==server.Uploads && server.Declarations==server.Uploads && server.Uploads>0 && job.WaitingBatch==null,"pending should only poll");
            Require(job.Step==6 && server.Received==count && financial==1,"resume without duplicate financial import");
            if(!cache.Partial)
            {
                var invalid=new Job();
                var reject=new MockServer(invalid,cache){Reject=true,Interrupt=false};
                using var client=new HttpClient(reject){BaseAddress=new Uri("https://invalid.invalid/")};
                var transfer=new Transfer(cache,invalid,client,()=>{},temp.FullName);
                try {await transfer.Run(()=>(Guid.NewGuid().ToString(),false));throw new Exception("accepted rejected file");}
                catch(InvalidDataException ex) when(ex.Message.Contains("回执")) {}
                Require(invalid.Step!=6,"false success");
            }
            using var source=File.OpenRead(input);
            Require(Fingerprint(source)==cache.ZipHash,"input modified");
            Console.WriteLine($"PASS offline total={cache.Files.Count} verified={count} reused={cache.Files.Count(x=>x.Reused)} pages={server.Pages} batches={server.Uploads} financial={financial} sourceUnchanged=true");
        }
        finally {temp.Delete(true);}
    }
}
