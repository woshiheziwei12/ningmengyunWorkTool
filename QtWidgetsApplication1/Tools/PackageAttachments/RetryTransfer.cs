using System.IO.Compression;
using System.Text.Json;
using System.Text.Json.Nodes;
using static Checks;

sealed partial class RetryService
{
    string Journal => Path.Combine(storage,$"{importId}-{RequestId}.json");
    static IEnumerable<List<Row>> Groups(List<Row> files)
    {
        var group=new List<Row>();
        long size=0;
        foreach(var row in files)
        {
            if(group.Count>0 && (group.Count==16 || size+row.Size>63*MB))
            {
                yield return group;
                group=new(); size=0;
            }
            group.Add(row);size+=row.Size;
        }
        if(group.Count>0) yield return group;
    }

    static (JsonArray,byte[]) Archive(List<Row> files)
    {
        using var stream=new MemoryStream();
        var list=new JsonArray();
        using(var zip=new ZipArchive(stream,ZipArchiveMode.Create,true))
        foreach(var row in files)
        {
            string path=$"file{list.Count:00}"+Path.GetExtension(row.Name);
            using var f=File.OpenRead(Local(row.Path));
            Require(f.Length==row.Size && Fingerprint(f)==row.Sha,"原件已变化，请先查原请求");
            f.Position=0;
            using var dest=zip.CreateEntry(path,CompressionLevel.Fastest).Open();
            f.CopyTo(dest);
            list.Add(Obj(new {AttachmentKey=row.Key,SizeBytes=row.Size,Sha256=row.Sha,EntryPath=path}));
        }
        Require(stream.Length<=(files.Count==1?128:64)*MB,"压缩包超过上传限制");
        return (list,stream.ToArray());
    }

    async Task Apply(JsonObject proposal,List<Row> files,JsonObject result)
    {
        Directory.CreateDirectory(storage);
        // A given preview may open only one request even across restarts.
        var review=result.Text("review");
        string marker=Path.Combine(storage,"review-"+review);
        if(File.Exists(marker)) {
            RequestId=Id(File.ReadAllText(marker));
            throw new InvalidDataException("此预览已提交，请按原请求号查询");
        }
        RequestId=Guid.NewGuid().ToString();
        using(var file=new FileStream(marker,FileMode.CreateNew,FileAccess.Write,FileShare.None))
        {
            file.Write(System.Text.Encoding.ASCII.GetBytes(RequestId));
            file.Flush(true);
        }
        var log=Obj(new {product,task,target,requestId=RequestId,
            expected=files.Select(r=>new {key=r.Key,sha=r.Sha,metadata=Hash(Obj(new {r.Name,owners=Owners(Obj(new {r.Owners}))}).ToJsonString())})});
        void Save()
        {
            File.WriteAllBytes(Journal+".tmp",JsonSerializer.SerializeToUtf8Bytes(log));
            File.Move(Journal+".tmp",Journal,true);
        }
        Save();
        string op="requests/"+RequestId;
        var opened=await Call(op,proposal);
        for(int n=0;n<19 && opened.Text("State")=="PendingImportSync";n++) {
            await Task.Delay(3000);
            opened=await Call(op,proposal);
        }
        int round=Num(opened,"RoundNo");
        session=opened["Session"].Text("SessionToken");
        Require(session!="" && round==Num(proposal,"PreviousRoundNo")+1,"尚未确认本轮会话，请先查原请求");
        var route=$"{op}/rounds/{round}";
        var lease=new System.Diagnostics.Stopwatch();
        async Task Renew()
        {
            if(lease.IsRunning && lease.Elapsed.TotalSeconds<45) return;
            await Call(route+"/renew",new {RequestId=Guid.NewGuid()},true);
            lease.Restart();
        }
        foreach(var group in Groups(files))
        {
            await Renew();
            var (members,payload)=Archive(group);
            await Renew();
            var check=(await Call(route+"/check",new {Members=members},true)).AsArray();
            Require(check.Count==group.Count && check.All(x=>Yes(x,"Eligible")) &&
                check.Select(x=>x.Text("AttachmentKey")).ToHashSet().SetEquals(group.Select(r=>r.Key)),"可上传范围已改变，请核对原请求");
            string batch=Guid.NewGuid().ToString();
            log["batch"]=batch; Save();
            var path=route+"/batches/"+batch;
            await Renew();
            var attempt=await Call(path+"/attempts",new {Members=members,ArchiveBytes=payload.Length,Sha256=Hash(payload)},true);
            if(!Yes(attempt,"BatchReceived"))
            {
                string attemptId=Id(attempt.Text("AttemptId"));
                log["attempt"]=attemptId;Save();
                await Renew();
                try { await Call($"{path}/attempts/{attemptId}/content",payload,true); }
                catch(Exception ex) when(ex is HttpRequestException or TaskCanceledException or JsonException)
                { /* A lost reply does not authorize a second PUT. Read the original receipt. */ }
            }
            for(int n=0;;n++)
            {
                await Renew();
                var receipt=await Call(path,null,true);
                var c=receipt["InternalCounts"];
                if(Yes(receipt,"BatchReceived") && new[]{"ActualEntryCount","ExtraEntryCount","AcceptedCount","SkippedCount"}.All(k=>Num(c,k)>=0))
                {
                    Require(Num(c,"AcceptedCount")==group.Count && Num(c,"ActualEntryCount")==group.Count &&
                        Num(c,"ExtraEntryCount")==0 && Num(c,"SkippedCount")==0,"整包回执与所选文件不一致，请查原请求");
                    break;
                }
                Require(n<34,"整包收件未确认，请查原请求");
                await Task.Delay(2000);
            }
        }
        await Renew();
        await Call(route+"/close",new {RequestId=Guid.NewGuid()},true);
        session="";
        result.Remove("review");
        await Status(result);
    }

    async Task Status(JsonObject result)
    {
        var page=await Pages("requests/"+RequestId);
        Require(Id(page.Text("RequestId"))==RequestId,"请求号不匹配");
        int round=Num(page,"RoundNo");
        var summary=page["TaskResult"];
        bool confirmed=page.Text("State")=="Closed" && Yes(summary,"ResultConfirmed") && Num(summary,"RoundNo")==round;
        result["requestId"]=RequestId; result["round"]=round;result["state"]=page.Text("State");
        result["confirmed"]=confirmed;result["taskResult"]=summary?.DeepClone();
        result["counts"]=page["Counts"]?.DeepClone();
        result["items"]=page["Items"]!.DeepClone();
        if(!confirmed || !File.Exists(Journal)) return;
        var log=Json(Journal);
        Require(log.Text("task")==task && log.Text("product")==product && log.Text("target")==target,"本地请求记录不匹配");
        var latest=await Pages("manifest");var missing=await Pages("files");
        Require(Num(latest,"RoundNo")==round && Num(missing,"RoundNo")==round,"轮次已变化，请核对最新清单");
        var saved=latest["Files"]!.AsArray().ToDictionary(r=>r.Text("AttachmentKey"));
        var remaining=missing["Items"]!.AsArray().Select(r=>r.Text("AttachmentKey")).ToHashSet();
        var rows=page["Items"]!.AsArray().ToDictionary(r=>r.Text("AttachmentKey"));
        var expected=log["expected"]!.AsArray();
        int verified=0;
        foreach(var item in expected)
        {
            var key=item.Text("key");
            if(rows.TryGetValue(key,out var row) && row.Text("Disposition")=="Accepted" && row.Text("ArchiveStage")=="Archived"
                && row!["Targets"] is JsonArray targets && targets.Count>0 && targets.All(v=>v.Text("Stage")=="Succeeded")
                && !remaining.Contains(key) && saved.TryGetValue(key,out var file) && file.Text("Sha256")==item.Text("sha")
                && Hash(Obj(new {Name=file.Text("Name"),owners=Owners(file!)}).ToJsonString())==item.Text("metadata")) verified++;
        }
        result["verified"]=verified;result["selected"]=expected.Count;result["remaining"]=remaining.Count;
        result["verifiedAll"]=verified==expected.Count && summary.Text("AccountingMode")=="Real";
    }
}
