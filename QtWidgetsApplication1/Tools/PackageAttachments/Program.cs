using System.IO.Compression;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using static Checks;

class Program
{
    static void Output(object message) => Console.WriteLine(JsonSerializer.Serialize(message));

    internal static void Prepare(string original,string target,Cache cache,Guid task)
    {
        File.Copy(original,target);
        File.SetAttributes(target,FileAttributes.Normal);
        using var zip=ZipFile.Open(target,ZipArchiveMode.Update);
        var entry=zip.Entries.Single(e=>e.Name.Equals("AccountSet.json",StringComparison.OrdinalIgnoreCase));
        byte[] bytes=new byte[entry.Length];
        using var stream=entry.Open();
        stream.ReadExactly(bytes);
        var reader=new Utf8JsonReader(bytes);
        var fields=new HashSet<string>();
        int offset=-1;
        while(reader.Read())
        {
            if(reader.CurrentDepth!=1 || reader.TokenType!=JsonTokenType.PropertyName) continue;
            var name=reader.GetString()!;
            Require(fields.Add(name),"财务包根字段重复");
            if(name!="AttachmentTaskId") continue;
            Require(reader.Read() && reader.GetGuid().ToString()==cache.TaskId && reader.ValueSpan.Length==36,"原任务标识无效");
            offset=checked((int)reader.TokenStartIndex+1);
        }
        Require(offset>0 && fields.IsSupersetOf(new[]{"ProServiceId","AAId","AccountSetType"}),"财务包缺少专业版字段");
        stream.Position=offset;
        stream.Write(Encoding.ASCII.GetBytes(task.ToString()));
    }

    static async Task<int> Main()
    {
        Console.InputEncoding=Console.OutputEncoding=new UTF8Encoding(false);
        Job? job=null;
        RetryService? retry=null;
        try
        {
            var args=JsonNode.Parse(Console.ReadLine()!)!;
            if(args.Text("action")=="retry")
            {
                using var api=new HttpClient(new HttpClientHandler{AllowAutoRedirect=false,UseCookies=false}) {
                    Timeout=TimeSpan.FromSeconds(110), MaxResponseContentBufferSize=64*1024*1024 };
                api.DefaultRequestHeaders.Add("ningmengcookie",args.Text("auth"));
                var home=Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),"LemonCloud","LemonWorkTool");
                retry=new RetryService(args.AsObject(),api,home);
                Output(new {ok=true,data=await retry.Run()});
                return 0;
            }
            string input=args.Text("input");
            Require(Path.IsPathFullyQualified(input) && !input.Replace('/','\\').StartsWith(@"\\") &&
                Path.GetExtension(input).Equals(".zip",StringComparison.OrdinalIgnoreCase),"请选择本地 ZIP 包");
            using var locked=File.OpenRead(input);
            var cache=new Cache(input,args.Text("root"));
            var summary=cache.Summary(args["all"]?.GetValue<bool>()==true);
            if(args.Text("action")=="inspect")
            {
                Output(new {ok=true,summary});return 0;
            }
            Require(args.Text("action")=="upload","未知的附件操作");
            if(!cache.CanSubmit(args["partial"]?.GetValue<bool>()==true))
            {
                Output(new {ok=false,summary,error="附件缺失或采集未完成，未提交财务包"});return 1;
            }
            var temp=args.Text("temp");
            var environment=args.Text("environment");
            var host=environment switch {
                "Pro"=>"https://accimport-attachment-migration.ningmengyun.com",
                "Dev2"=>"https://accimport-attachment-migration-test.ningmengyun.com",
                _=>throw new InvalidDataException("环境无效") };
            var key=Hash(JsonSerializer.Serialize(new[]{environment,args.Text("user"),args.Text("service"),args.Text("importer"),cache.ZipHash}));
            var dir=Directory.CreateDirectory(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                "LemonCloud","LemonWorkTool","attachment-jobs")).FullName;
            var file=Path.Combine(dir,key+".json");
            using var guard=File.Open(file+".lock",FileMode.OpenOrCreate,FileAccess.ReadWrite,FileShare.None);
            var plan=Transfer.Plan(cache);
            Require(args.Text("expectedPlan")=="" || args.Text("expectedPlan")==Hash(cache.ZipHash+plan),"账套或附件已变化，请重新预检查");
            job=File.Exists(file)?Json(file).Deserialize<Job>()!:new Job {Plan=plan};
            if(job.Step==6) job=new Job {Plan=plan};
            Require(plan==job.Plan,"本次缓存与尚未完成的上传不一致，请先核对原任务");
            void Save()
            {
                File.WriteAllBytes(file+".tmp",JsonSerializer.SerializeToUtf8Bytes(job));
                File.Move(file+".tmp",file,true);
            }
            Prepare(input,Path.Combine(temp,"financial.zip"),cache,job.Id);
            Save();
            using var client=new HttpClient(new HttpClientHandler{AllowAutoRedirect=false,UseCookies=false}) {
                BaseAddress=new Uri(host+"/products/pro/api/attachment-migration/v1/"),Timeout=TimeSpan.FromMinutes(2),
                MaxResponseContentBufferSize=2097152 };
            client.DefaultRequestHeaders.Add("ningmengcookie",args.Text("auth"));
            client.DefaultRequestHeaders.Add("X-Attachment-Machine",job.Machine.ToString());
            var transfer=new Transfer(cache,job,client,Save,temp);
            await transfer.Run(()=>{
                Output(new {finance=true,taskId=job.Id,sourceAccount=cache.Account,software=cache.Software});
                var reply=JsonNode.Parse(Console.ReadLine()!)!;
                return (reply.Text("importId"),reply["rejected"]?.GetValue<bool>()==true);
            });
            Output(new {ok=true,summary,importId=job.ImportId,taskId=job.Id,received=cache.Available.Count()});
            return 0;
        }
        catch(Exception ex)
        {
            var why=ex switch {
                InvalidDataException => ex.Message,
                HttpRequestException or TaskCanceledException => "附件服务连接失败，请用相同参数继续",
                IOException or UnauthorizedAccessException => "文件读取失败或上传正在进行，请检查缓存与目录权限",
                _=>"财务包、附件索引或服务响应格式不正确" };
            if(retry!=null) {
                if(ex is not InvalidDataException) why=ex is HttpRequestException or TaskCanceledException
                    ?"附件服务连接失败，请核对环境及原请求状态":"附件计划、文件或服务响应无效";
                Output(new {ok=false,error=why,requestId=retry.RequestId});
            } else Output(new {ok=false,error=why,taskId=job?.Id,importId=job?.ImportId,
                confirmedBatches=job?.Attempts.Count,waitingBatch=job?.WaitingBatch,waitingAttempt=job?.WaitingAttempt,
                batchNumber=job?.WaitingNumber,pendingMembers=job?.PendingMembers,financePending=job?.FinancePending});
            return 1;
        }
    }
}
