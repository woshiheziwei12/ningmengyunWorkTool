using System.IO.Compression;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Security.Cryptography;
using System.Text.RegularExpressions;
using static Checks;

static class Checks
{
    public static void Require(bool ok, string why)
    {
        if (!ok) throw new InvalidDataException(why);
    }
    public static string Text(this JsonNode? node, string field) => node?[field]?.ToString() ?? "";
    public static string Key(string s, int length = 200)
    {
        Require(s.Length > 0 && s.Length <= length && s == s.Trim() && !s.Any(char.IsControl), "附件名称或标识无效");
        return s;
    }
    public static string Hash(byte[] b) => Convert.ToHexString(SHA256.HashData(b)).ToLowerInvariant();
    public static string Hash(string s) => Hash(Encoding.UTF8.GetBytes(s));
    public static string Fingerprint(Stream s) => Convert.ToHexString(SHA256.HashData(s)).ToLowerInvariant();
    public static bool IsHash(string s) => Regex.IsMatch(s, @"\A[0-9a-f]{64}\z");
    public static JsonNode Json(string path)
    {
        using var stream = File.OpenRead(path);
        Require(stream.Length <= 64 * 1024 * 1024, "缓存索引过大");
        return JsonNode.Parse(stream) ?? throw new InvalidDataException("缓存 JSON 为空");
    }
}

record Binding(string BusinessType, string OwnerIdentifier);
record Proof(bool LocalFileCommitted, bool ResponseAccepted, string? SourceSha256, long? SourceSizeBytes, bool TransferEndedNormally);
record Source(string Path, string? Entry = null)
{
    public void Read(Action<Stream> use)
    {
        if (Entry == null) { using var stream = File.OpenRead(Path); use(stream); return; }
        using var zip = ZipFile.OpenRead(Path);
        using var member = zip.GetEntry(Entry)!.Open();
        use(member);
    }
}
record Item(string AttachmentKey, string Name, Binding[] Bindings, string ContentKind)
{
    public long SizeBytes;
    public string Sha256 = "";
    public Proof? Validation;
    public Source? Original;
    public bool Reused;
    public object Manifest => new { AttachmentKey, Bindings, ContentKind, Name };
    public string Entry => "files/" + Hash(AttachmentKey) + ".bin";
}

sealed class Cache
{
    readonly string root;
    readonly Dictionary<string, JsonNode> taskFiles = new(StringComparer.Ordinal);
    readonly Dictionary<string, JsonNode> blocks = new();
    readonly Dictionary<string, Dictionary<string, JsonNode>> indexes = new();
    readonly HashSet<Binding> owners = new();
    public readonly List<Item> Files = new();
    public readonly string TaskId, Software, Account, ZipHash, Discovery;
    public IEnumerable<Item> Available => Files.Where(x => x.Original != null);
    public bool CanSubmit(bool allowPartial) => Available.Any() && (!Partial || allowPartial);
    public bool Partial => Discovery != "Complete" || Available.Count() != Files.Count;
    public object Summary(bool all=false) => new { plan=Hash(ZipHash+Transfer.Plan(this)), sourceTaskId = TaskId, total = Files.Count, available = Available.Count(),
        contentKinds=Files.GroupBy(x=>x.ContentKind).ToDictionary(g=>g.Key,g=>g.Count()), reused = Files.Count(x => x.Reused), missing = Files.Count - Available.Count(), discovery = Discovery,
        complete = !Partial, missingItems = Files.Where(x => x.Original == null).Take(all?int.MaxValue:30)
            .Select(x => new { key = x.AttachmentKey, name = x.Name }) };

    // Cache files are untrusted. Do not follow links, absolute paths or NTFS streams.
    string Inside(string relative)
    {
        Require(!Path.IsPathRooted(relative) && !relative.Contains(':'), "缓存引用必须是根目录内相对路径");
        var path = root;
        foreach (var part in relative.Replace('\\','/').Split('/'))
        {
            Require(part is not ("" or "." or "..") && !part.EndsWith('.') && !part.EndsWith(' '), "缓存引用路径无效");
            path = Path.Combine(path, part);
            if (File.Exists(path) || Directory.Exists(path))
                Require((File.GetAttributes(path) & FileAttributes.ReparsePoint) == 0, "缓存路径不允许符号链接");
        }
        return path;
    }

    public Cache(string input, string directory)
    {
        Require(Path.IsPathFullyQualified(input) && Path.IsPathFullyQualified(directory), "请选择本地 AttachmentMigration 目录");
        input=Path.GetFullPath(input);
        root = Path.TrimEndingDirectorySeparator(Path.GetFullPath(directory));
        Require(!input.StartsWith(@"\\") && !root.StartsWith(@"\\") && Directory.Exists(root), "请选择本地 AttachmentMigration 目录");
        Require((File.GetAttributes(root) & FileAttributes.ReparsePoint) == 0, "缓存根目录不允许链接");
        using var stream = File.OpenRead(input);
        ZipHash = Fingerprint(stream);
        stream.Position = 0;
        using var zip = new ZipArchive(stream, ZipArchiveMode.Read);
        var entries = zip.Entries.Where(e => e.Name.Equals("AccountSet.json",StringComparison.OrdinalIgnoreCase)).ToList();
        Require(entries.Count == 1 && entries[0].Length <= 512L*1024*1024, "ZIP 须包含唯一且不超过 512 MB 的 AccountSet.json");
        using var data = entries[0].Open();
        using var doc = JsonDocument.Parse(data);
        var a = doc.RootElement;
        Require(a.TryGetProperty("ImportAttachments",out var enabled) && enabled.ValueKind == JsonValueKind.True &&
            a.TryGetProperty("AttachmentTaskId",out _) , "财务包没有附件任务标识，无法确认归属");
        TaskId = a.GetProperty("AttachmentTaskId").GetGuid().ToString();
        Software = a.GetProperty("SoftwareID").ToString();
        Account = Key(a.GetProperty("AttachmentSourceAccountKey").ToString());
        Discovery = a.GetProperty("AttachmentDiscoveryState").ToString();
        Require(TaskId != Guid.Empty.ToString() && int.TryParse(Software,out var id) && id > 0 &&
            Discovery is "Complete" or "Incomplete", "附件采集标识或状态无效");
        CollectOwners(a, "");
        LoadTask();
        JsonNode? history = null;
        if (Directory.Exists(Inside("imports")))
            foreach (var child in Directory.EnumerateDirectories(Inside("imports")))
            {
                if (!Guid.TryParseExact(Path.GetFileName(child),"D",out var import)) continue;
                var path = Inside($"imports/{Path.GetFileName(child)}/manifest.json");
                if (!File.Exists(path)) continue;
                JsonNode manifest;
                try { manifest = Json(path); } catch (JsonException) { continue; }
                if (!string.Equals(manifest.Text("AttachmentTaskId"),TaskId,StringComparison.OrdinalIgnoreCase)) continue;
                Require(history == null && Guid.Parse(manifest.Text("ImportId")) == import, "多个清单匹配或导入身份不一致");
                history = manifest;
            }
        if (history != null)
            foreach (var v in history["Files"]!.AsArray()) Add(v!,true);
        else
            foreach (var v in taskFiles.Values) Add(TaskManifest(v),false);
        Require(Files.Count > 0 && Files.Count <= 100000 && Files.Select(x => x.AttachmentKey).Distinct().Count() == Files.Count,
            "未找到匹配清单、附件键重复或数量超限");
        if (taskFiles.Count>0)
            Require(taskFiles.Keys.ToHashSet().SetEquals(Files.Select(x=>x.AttachmentKey)),"历史清单与原任务附件键不一致");
        if (Discovery == "Complete")
            Require(a.GetProperty("AttachmentCount").GetInt32() == Files.Count, "财务包和附件清单数量不一致");
        Files.Sort((x,y) => string.CompareOrdinal(x.AttachmentKey,y.AttachmentKey));
        Recover();
    }

    void CollectOwners(JsonElement e, string type)
    {
        if (e.ValueKind == JsonValueKind.Array) { foreach (var child in e.EnumerateArray()) CollectOwners(child,type); return; }
        if (e.ValueKind != JsonValueKind.Object) return;
        if (type.Length != 0 && e.TryGetProperty(type=="Voucher"?"VchIdentifier":"AttachmentOwnerIdentifier",out var id)
            && id.ValueKind == JsonValueKind.String && !string.IsNullOrEmpty(id.GetString())) owners.Add(new(type,id.GetString()!));
        foreach (var p in e.EnumerateObject())
        {
            var kind = p.Name switch { "GLVoucherList"=>"Voucher", "GLInvoiceList"=>"Invoice", "GLJournalList"=>"Journal",
                "GLFixedAssetList"=>"Asset", "SalaryRecords" or "GLSalaryList"=>"Salary", _=>type };
            if (p.Value.ValueKind is JsonValueKind.Array or JsonValueKind.Object) CollectOwners(p.Value,kind);
        }
    }

    string taskDir = "";
    void LoadTask()
    {
        foreach (var name in new[]{TaskId,"done-"+TaskId})
        {
            taskDir = "tasks/"+name;
            var path = Inside(taskDir+"/task.json");
            if (!File.Exists(path)) continue;
            var meta = Json(path);
            var task = meta["task"]!;
            Require(task.Text("TaskId")==TaskId && task.Text("SourceSoftware")==Software &&
                task.Text("SourceAccountKey")==Account, "原任务与财务包来源不一致");
            foreach (var h in meta["pages"]!.AsObject().Select(x=>x.Value!.ToString()))
            {
                Require(IsHash(h), "原任务分页标识错误");
                var bytes = File.ReadAllBytes(Inside($"{taskDir}/{h}.json"));
                Require(Hash(bytes)==h, "原任务分页已损坏");
                foreach (var pair in JsonNode.Parse(bytes)!.AsObject())
                    if (pair.Value is JsonObject v && v.ContainsKey("DownloadState"))
                        taskFiles.Add(Key(v.Text("AttachmentKey")),v);
            }
            break;
        }
    }

    JsonNode TaskManifest(JsonNode row)
    {
        if (row["ManifestJson"] is JsonObject data) return data;
        var h = row.Text("ManifestBlock");
        Require(IsHash(h),"缺少附件归属块");
        if (!blocks.TryGetValue(h,out var block))
        {
            var bytes = File.ReadAllBytes(Inside($"{taskDir}/manifest-{h}.json"));
            Require(Hash(bytes)==h,"附件归属块已损坏");
            blocks[h] = block = JsonNode.Parse(bytes)!;
            Require(block.Text("TaskId")==TaskId,"附件归属块与财务包不匹配");
        }
        return block["files"]![row.Text("AttachmentKey")]!;
    }

    JsonNode? Index(string relative, Item file)
    {
        var parts = relative.Split('/');
        Require(parts.Length==5 && parts[0]=="accounts" && IsHash(parts[1]) && parts[3]=="files","附件原件引用格式错误");
        string group = string.Join("/",parts.Take(3));
        if (!indexes.TryGetValue(group,out var map))
        {
            map = indexes[group] = new();
            var header = Inside(group+"/manifest.json");
            if (!File.Exists(header)) return null;
            var index = Json(header);
            Require(index.Text("groupId")==parts[2],"缓存组不匹配");
            foreach (var page in index["pages"]!.AsArray())
            {
                var h = page!.ToString();
                Require(IsHash(h),"缓存页标识错误");
                var path = Inside($"{group}/pages/{h}.json");
                if (!File.Exists(path)) continue;
                var bytes=File.ReadAllBytes(path);
                Require(Hash(bytes)==h,"原件索引页已损坏");
                foreach (var pair in JsonNode.Parse(bytes)!["files"]!.AsObject()) map.Add(pair.Key,pair.Value!);
            }
        }
        var key=Hash(file.AttachmentKey);
        if (!map.TryGetValue(key,out var entry) || entry.Text("path") != "files/"+parts[4]) return null;
        Require(entry.Text("sourceFile")==key && entry["owners"]!.AsArray().Select(x=>x!.ToString()).ToHashSet()
            .SetEquals(file.Bindings.Select(x=>x.BusinessType+":"+Hash(x.OwnerIdentifier))),"原件索引的附件归属冲突");
        return entry;
    }

    static Binding[] Bindings(JsonNode v,bool history) => v[history?"Owners":"Bindings"]!.AsArray()
        .Select(x=>new Binding(x.Text("BusinessType"),Key(x.Text(history?"BusinessId":"OwnerIdentifier"))))
        .OrderBy(x=>x.BusinessType,StringComparer.Ordinal).ThenBy(x=>x.OwnerIdentifier,StringComparer.Ordinal).ToArray();

    internal static string Kind(params string[] values)
    {
        var kinds=values.Where(k=>k!="").Distinct(StringComparer.Ordinal).ToArray();
        Require(kinds.Length<=1,"原任务、历史清单和缓存索引的附件类型冲突");
        var kind=kinds.FirstOrDefault()??"Original";
        Require(kind is "Original" or "PageSnapshot" or "SourceImage" or "ApiDerivedWorkbook","不支持的附件内容类型");
        return kind;
    }

    void Add(JsonNode v,bool history)
    {
        string key = Key(v.Text("AttachmentKey"));
        taskFiles.TryGetValue(key,out var row);
        var raw = row == null ? null : TaskManifest(row);
        var bindings = Bindings(v,history);
        Require(bindings.Length is >0 and <=100 && bindings.Distinct().Count()==bindings.Length && bindings.All(owners.Contains),
            "附件找不到对应的财务单据或归属重复");
        if (raw != null) Require(raw.Text("AttachmentKey")==key && bindings.SequenceEqual(Bindings(raw,false)), "历史清单与任务归属冲突");
        var item = new Item(key,Key(v.Text("Name"),260),bindings,Kind(raw.Text("ContentKind"),v.Text("ContentKind")));
        var rel=v.Text("LocalFile").Replace('\\','/');
        if (rel=="" && row!=null)
        {
            var original = row.Text("LocalPath").Replace('\\','/');
            var marker = original.LastIndexOf("/AttachmentMigration/",StringComparison.OrdinalIgnoreCase);
            if (marker>=0) rel=original[(marker+"/AttachmentMigration/".Length)..];
        }
        JsonNode? entry=null;
        if (rel.StartsWith("accounts/",StringComparison.Ordinal)) entry=Index(rel,item);
        else if (rel.Length!=0) Require(rel.StartsWith($"managed-content/{TaskId}/",StringComparison.Ordinal) && row!=null,"缓存文件不属于当前任务");
        item=item with { ContentKind=Kind(raw.Text("ContentKind"),v.Text("ContentKind"),entry.Text("kind")) };
        Files.Add(item);
        if (row?.Text("DownloadState")=="DownloadSucceeded")
        {
            item.Sha256=row.Text("Sha256");
            item.SizeBytes=row["SizeBytes"]!.GetValue<long>();
            item.Validation=row["ValidationJson"]?.Deserialize<Proof>();
            if (entry!=null) Require(entry.Text("sha256")==item.Sha256,"缓存与原任务的文件摘要不一致");
        }
        else if (entry!=null)
        {
            item.Sha256=entry.Text("sha256");
            item.SizeBytes=entry["sizeBytes"]!.GetValue<long>();
            item.Validation=entry["validation"]?.Deserialize<Proof>();
        }
        if(history && item.Validation!=null)
            Require((v.Text("Sha256")=="" || v.Text("Sha256")==item.Sha256)
                && (v["SizeBytes"]==null || v["SizeBytes"]!.GetValue<long>()==item.SizeBytes),"历史清单与缓存文件摘要或大小不一致");
        if (item.Validation is not { LocalFileCommitted:true, TransferEndedNormally:true, ResponseAccepted:true } proof
            || !IsHash(item.Sha256) || item.SizeBytes is <=0 or >134217728 ||
            (proof.SourceSha256!=null && proof.SourceSha256!=item.Sha256) ||
            (proof.SourceSizeBytes!=null && proof.SourceSizeBytes!=item.SizeBytes)) { item.Validation=null;return; }
        if (rel.Length==0) return;
        var path=Inside(rel);
        if (File.Exists(path) && new FileInfo(path).Length==item.SizeBytes)
        {
            using var file=File.OpenRead(path);
            if (Fingerprint(file)==item.Sha256) item.Original=new(path);
        }
    }

    void Recover()
    {
        var byEntry = Files.Where(x=>x.Original==null && x.Validation!=null).ToDictionary(x=>x.Entry);
        var folder=Inside($"packages/{TaskId}");
        if (byEntry.Count>0 && Directory.Exists(folder))
            foreach (var dir in Directory.EnumerateDirectories(folder))
            {
                var rel=$"packages/{TaskId}/{Path.GetFileName(dir)}";
                foreach (var f in Directory.EnumerateFiles(Inside(rel),"*.zip"))
                {
                    using var zip=ZipFile.OpenRead(Inside(rel+"/"+Path.GetFileName(f)));
                    foreach (var e in zip.Entries)
                        if (byEntry.TryGetValue(e.FullName,out var item) && item.SizeBytes==e.Length)
                        {
                            using var s=e.Open();
                            if (Fingerprint(s)==item.Sha256) item.Original=new(f,e.FullName);
                        }
                }
            }
        var copies=Available.GroupBy(x=>(x.Sha256,x.SizeBytes)).ToDictionary(g=>g.Key,g=>g.First().Original);
        foreach (var item in Files.Where(x=>x.Original==null && x.Validation!=null))
            if (copies.TryGetValue((item.Sha256,item.SizeBytes),out var src)) {item.Original=src;item.Reused=true;}
    }
}
