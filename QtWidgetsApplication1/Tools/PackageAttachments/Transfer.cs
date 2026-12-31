using System.IO.Compression;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Text.Encodings.Web;
using System.Net.Http.Headers;
using static Checks;

// Save identities and receipts only. Replaying Create with the same request recovers the session.
sealed class Job
{
    public Guid Id { get; set; } = Guid.NewGuid();
    public Guid Create { get; set; } = Guid.NewGuid();
    public Guid Machine { get; set; } = Guid.NewGuid();
    public Guid Ready { get; set; } = Guid.NewGuid();
    public Guid Close { get; set; } = Guid.NewGuid();
    public string Started { get; set; } = DateTime.UtcNow.ToString("yyyy-MM-ddTHH:mm:ss.fffZ");
    public string Plan { get; set; } = "";
    public string ImportId { get; set; } = "";
    public Guid? WaitingBatch { get; set; }
    public Guid? WaitingAttempt { get; set; }
    public int? WaitingNumber { get; set; }
    public int? PendingMembers { get; set; }
    public bool FinancePending { get; set; }
    public int Step { get; set; }
    public Dictionary<int, Guid> Attempts { get; set; } = new();
}

sealed class Transfer(Cache cache, Job job, HttpClient http, Action save, string temp, int receiptSeconds=180)
{
    const long MiB = 1024*1024;
    readonly string round = $"tasks/{job.Id}/rounds/1/";
    static readonly JsonSerializerOptions Options = new() { Encoder = JavaScriptEncoder.UnsafeRelaxedJsonEscaping };
    // Protocol DTOs below are declared in ordinal key order, including Binding and Proof.
    static byte[] Encode(object value) => JsonSerializer.SerializeToUtf8Bytes(value,Options);
    static Guid Stable(string s) => new(Convert.FromHexString(Hash(s)[..32]));
    static string Digest(object value) => Hash(Encode(value));
    public static string Plan(Cache cache) => Digest(cache.Files.Select(x=>new { x.Manifest,x.Sha256,x.SizeBytes,x.Validation, available=x.Original!=null }));
    DateTime renewed;

    async Task<JsonNode> Send(string path, object? payload=null, HttpMethod? method=null, string? archive=null)
    {
        using var req=new HttpRequestMessage(method ?? HttpMethod.Post,path);
        if (archive!=null)
        {
            req.Content=new StreamContent(File.OpenRead(archive));
            req.Content.Headers.ContentType=new MediaTypeHeaderValue("application/zip");
        }
        else if (payload!=null)
        {
            var bytes=Encode(payload);
            Require(bytes.Length<=2*MiB,"附件控制页超过 2 MB");
            req.Content=new ByteArrayContent(bytes);
            req.Content.Headers.ContentType=new MediaTypeHeaderValue("application/json");
        }
        using var res=await http.SendAsync(req);
        if (archive!=null && ((int)res.StatusCode>=500 || (int)res.StatusCode==408))
            throw new HttpRequestException("附件上传回执未知");
        Require(res.IsSuccessStatusCode, $"附件服务 HTTP {(int)res.StatusCode}，请核对登录环境与任务状态");
        if (archive!=null) return new JsonObject(); // 202 only acknowledges transport.
        var body=JsonNode.Parse(await res.Content.ReadAsByteArrayAsync());
        Require(body.Text("Code")=="Ok" && body?["Data"] is JsonObject,"附件服务未确认请求");
        return body!["Data"]!;
    }
    async Task Command(string kind,Guid id,int revision,string[]? keys=null)
    {
        var reply=await Send(round+kind,new {RequestId=id,ReportRevision=revision,ReadyAttachmentKeys=keys});
        Require(reply.Text("TaskId")==job.Id.ToString() && reply.Text("RoundNo")=="1","附件会话身份不匹配");
        renewed=DateTime.UtcNow;
    }
    async Task Renew()
    {
        if ((DateTime.UtcNow-renewed).TotalSeconds>45)
            await Command("renew",Guid.NewGuid(),job.Step>=5?2:job.Step>=2?1:0);
    }
    object Reason(string stage,string key) => new {
        BusinessType=(string?)null, Code=stage=="Download"?"LocalContentExpired":"DiscoveryIncomplete",
        Message=stage=="Download"?"本地缓存缺少可验证原件":"原始采集清单未完成", OccurredAtUtc=job.Started,
        OwnerIdentifier=(string?)null, ReasonId=Stable(job.Id+stage+key), Stage=stage };
    object Report(Item x,Guid? attempt)
    {
        bool ok=x.Original!=null;
        return new { x.AttachmentKey, ClientReceiveAttemptId=attempt, ClientUploadState=attempt.HasValue?"ReceiptAccepted":"NotAttempted",
            DownloadState=ok?"Succeeded":"Failed", Reasons=ok?Array.Empty<object>():new[]{Reason("Download",x.AttachmentKey)},
            Sha256=ok?x.Sha256:null, SizeBytes=ok?(long?)x.SizeBytes:null, Validation=ok?x.Validation:null };
    }
    static List<object[]> Pages(object[] files)
    {
        var pages=new List<object[]>(); var buf=new List<object>(); int bytes=0;
        foreach(var item in files)
        {
            var size=Encode(item).Length+1;
            Require(size<2*MiB-512,"附件单项元数据过大");
            if (buf.Count==500 || size+bytes>=2*MiB-512) { pages.Add(buf.ToArray());buf.Clear();bytes=0; }
            buf.Add(item); bytes+=size;
        }
        if(buf.Count>0) pages.Add(buf.ToArray());
        Require(pages.Count<=200,"附件清单超过服务端分页限制");
        return pages;
    }
    async Task Publish(bool report,bool final,object[] files)
    {
        var pages=Pages(files);
        var kind=report?"reports":"manifest";
        int revision=final?2:1;
        for(int i=0;i<pages.Count;i++)
        {
            await Renew();
            var page=new { Files=pages[i],PageCount=pages.Count,Revision=revision };
            var confirmed=await Send($"{round}{kind}/pages/{i+1}",new {Digest=Digest(page),page.Files,page.PageCount,page.Revision},HttpMethod.Put);
            Require(confirmed["Persisted"]?.GetValue<bool>()==true,"服务端未保存附件页");
        }
        var commit=await Send(round+kind+"/commit",new { Revision=revision,PageCount=pages.Count,FileCount=files.Length,
            Digest=Digest(files),DiscoveryState=report?null:cache.Discovery, SourceWorkEnded=report,UploadWorkEnded=final,
            Reasons=report || cache.Discovery=="Complete"?Array.Empty<object>():new[]{Reason("Discovery","")} });
        Require(commit[report?"ReportAccepted":"ManifestAccepted"]?.GetValue<bool>()==true,"服务端未确认附件清单或报告");
    }

    internal static IEnumerable<Item[]> Batches(Cache cache)
    {
        long size=0; var group=new List<Item>();
        foreach(var item in cache.Available)
        {
            if(group.Count>0 && (size+item.SizeBytes>63*MiB || group.Count==16))
            {
                yield return group.ToArray(); group.Clear();size=0;
            }
            group.Add(item); size+=item.SizeBytes;
        }
        if(group.Count>0) yield return group.ToArray();
    }
    internal static void Build(string path,Item[] items)
    {
        using var output=File.Create(path);
        using var zip=new ZipArchive(output,ZipArchiveMode.Create);
        foreach(var item in items)
        {
            var entry=zip.CreateEntry(item.Entry,CompressionLevel.Fastest);
            entry.LastWriteTime=new DateTimeOffset(2000,1,1,0,0,0,TimeSpan.Zero);
            using var dest=entry.Open();
            item.Original!.Read(s=>{
                using var hash=System.Security.Cryptography.IncrementalHash.CreateHash(System.Security.Cryptography.HashAlgorithmName.SHA256);
                byte[] buffer=new byte[81920]; long count=0;
                for(int n;(n=s.Read(buffer))>0;)
                {
                    count+=n; Require(count<=item.SizeBytes,"原件大小变化");
                    hash.AppendData(buffer,0,n); dest.Write(buffer,0,n);
                }
                Require(count==item.SizeBytes && Convert.ToHexString(hash.GetHashAndReset()).ToLowerInvariant()==item.Sha256,"原件已改变，停止上传");
            });
        }
    }
    async Task<Guid> Batch(int index,Item[] items)
    {
        var id=Stable($"{job.Id}/batch/{index}");
        var route=$"{round}batches/{id}";
        if(job.WaitingBatch.HasValue)
        {
            Require(job.WaitingBatch==id && job.WaitingAttempt.HasValue && job.WaitingAttempt!=Guid.Empty,
                "待确认批次与续传任务不一致");
            return await WaitForReceipt(route,id,job.WaitingAttempt!.Value,items);
        }
        var path=Path.Combine(temp,"batch.zip");
        Build(path,items);
        using var data=File.OpenRead(path);
        Require(data.Length <= (items.Length==1?128:64)*MiB,"附件压缩包超过服务端限制");
        var attempt=await Send(route+"/attempts",new { ArchiveBytes=data.Length, Sha256=Fingerprint(data),
            Members=items.Select(x=>new { x.AttachmentKey, EntryPath=x.Entry,x.Sha256,x.SizeBytes }) });
        Require(attempt.Text("BatchId")==id.ToString() && attempt.Text("AttemptId").Length==36,"批次标识不匹配");
        var aid=Guid.Parse(attempt.Text("AttemptId"));
        Require(aid!=Guid.Empty,"上传尝试标识为空");
        if (!attempt["BatchReceived"]!.GetValue<bool>())
        {
            try { await Send($"{route}/attempts/{aid}/content",null,HttpMethod.Put,path); }
            catch(Exception ex) when(ex is HttpRequestException or TaskCanceledException) { /* Verify before considering another attempt. */ }
        }
        job.WaitingBatch=id;
        job.WaitingAttempt=aid;
        job.WaitingNumber=index+1;
        save();
        return await WaitForReceipt(route,id,aid,items);
    }

    async Task<Guid> WaitForReceipt(string route,Guid id,Guid aid,Item[] items)
    {
        // Receiving the ZIP precedes the worker's individual member decisions.
        // Poll only the declared batch. Never re-send its content on a pending receipt.
        var expected=items.Select(x=>x.AttachmentKey).ToHashSet();
        var clock=System.Diagnostics.Stopwatch.StartNew();
        do
        {
            await Renew();
            JsonNode? receipt=null;
            try { receipt=await Send(route,null,HttpMethod.Get); }
            catch(Exception ex) when(ex is HttpRequestException or TaskCanceledException) { }
            if(receipt==null) { await Task.Delay(1000); continue; }
            Require(receipt.Text("BatchId")==id.ToString(),"附件回执批次不匹配");
            if(receipt["BatchReceived"]?.GetValue<bool>()==true)
            {
                var members=receipt["Members"]!.AsArray();
                Require(members.Count==items.Length && members.Select(v=>v.Text("AttachmentKey")).ToHashSet().SetEquals(expected),
                    "附件回执编号或数量与声明不一致，请核对原批次");
                Require(members.All(v=>v.Text("State") is "Pending" or "Accepted"),"附件回执含拒收或未知状态，请核对原批次");
                int pending=members.Count(v=>v.Text("State")=="Pending");
                if(pending==0) return aid;
                if(job.PendingMembers!=pending) { job.PendingMembers=pending;save(); }
            }
            await Task.Delay(1000);
        } while(clock.Elapsed.TotalSeconds<receiptSeconds);
        throw new InvalidDataException($"第 {job.WaitingNumber} 批回执未确认，已保留任务。使用原参数继续查询原批次，不要重新导账。");
    }
    public async Task Run(Func<(string ImportId,bool Rejected)> financial)
    {
        if(job.Step==6) return;
        var session=await Send("tasks",new {SchemaVersion=1,RequestId=job.Create,TaskId=job.Id,MachineId=job.Machine,
            SourceSoftware=cache.Software,SourceAccountKey=cache.Account});
        Require(session.Text("TaskId")==job.Id.ToString() && session.Text("RoundNo")=="1","任务注册身份不一致");
        http.DefaultRequestHeaders.Add("X-Attachment-Session",Key(session.Text("SessionToken"),128));
        renewed=DateTime.UtcNow;
        void Advance(int n) { job.Step=n; save(); }
        if(job.Step<1) {await Publish(false,false,cache.Files.Select(x=>x.Manifest).ToArray());Advance(1);}
        if(job.Step<2) {await Publish(true,false,cache.Files.Select(x=>Report(x,null)).ToArray());Advance(2);}
        if(job.Step<3) {await Command("ready",job.Ready,1,new[]{cache.Available.First().AttachmentKey});Advance(3);}
        if(job.ImportId=="")
        {
            Require(!job.FinancePending,"财务提交结果未确认，请先核对导入历史，禁止重复导账");
            job.FinancePending=true;save();
            var (importId,rejected)=financial();
            if(rejected && string.IsNullOrEmpty(importId))
            {
                job.FinancePending=false;save();
                throw new InvalidDataException("财务包未受理，请修正后重试");
            }
            Require(Guid.TryParse(importId,out var id) && id!=Guid.Empty,"财务导入未确认，请先核对导入历史，禁止重复导账");
            job.ImportId=importId;
            job.FinancePending=false;save();
        }
        var accepted=new Dictionary<string,Guid>();
        int index=0;
        foreach(var items in Batches(cache))
        {
            if (!job.Attempts.TryGetValue(index,out var attempt))
            {
                await Renew();
                job.Attempts[index]=attempt=await Batch(index,items);
                job.WaitingBatch=null;job.WaitingAttempt=null;
                job.WaitingNumber=null;job.PendingMembers=null;
                save();
            }
            foreach(var file in items) accepted.Add(file.AttachmentKey,attempt);
            index++;
        }
        if(job.Step<5)
        {
            await Publish(true,true,cache.Files.Select(x=>Report(x,accepted.TryGetValue(x.AttachmentKey,out var id)?id:null)).ToArray());
            Advance(5);
        }
        await Command("close",job.Close,2);
        Advance(6);
    }
}
