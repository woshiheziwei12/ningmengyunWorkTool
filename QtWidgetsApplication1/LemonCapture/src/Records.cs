using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Text;
using System.Web.Script.Serialization;

namespace LemonCapture
{
    internal sealed class Record
    {
        public string Time="", Source="", Method="", Status="", Url="", RequestHeaders="", RequestBody="", ResponseHeaders="", ResponseBody="", Duration="", Note="";
        public int Pid;
        internal string Summary {
            get {return Url+"\r\n\r\n"+Method+"    "+Status+"    "+Duration+"\r\n"+Time+"    "+Source+
                (Pid>0?"    PID "+Pid:"")+"\r\n\r\n"+Note;}
        }
        internal bool Matches(string text)
        {
            if (text.Length == 0) return true;
            foreach (var s in new[]{Url,Status,Method,RequestHeaders,ResponseHeaders,RequestBody,ResponseBody,Source,Pid.ToString()})
                if (s.IndexOf(text,StringComparison.OrdinalIgnoreCase)>=0) return true;
            return false;
        }
        internal int Size {get {return 300 + Url.Length + RequestHeaders.Length + ResponseHeaders.Length + RequestBody.Length + ResponseBody.Length;}}
    }

    internal static class CaptureLimits
    {
        // Keep engine.py and CaptureBridge's filtered-result limit in sync.
        internal const int Body = 4 * 1024 * 1024;
        internal const int Headers = 1024 * 1024;
        internal const int Records = 30000;
        internal const int RetainedCharacters = 80000000;
        internal const int HarBytes = 256 * 1024 * 1024;
        // JSON escaping can expand each character to six characters.
        internal const int RecordJson = 64 * 1024 * 1024;
        internal const int ExportJson = 512 * 1024 * 1024;
    }

    internal static class CaptureText
    {
        internal const int Limit = CaptureLimits.Body;
        internal static string Body(string text)
        {
            if (text.Length>Limit) return "[超过 4 MiB，省略正文]";
            // Preserve the received text, including whitespace, numeric precision
            // and incomplete JSON, for inspection and export.
            return text;
        }
    }

    internal static class Har
    {
        static object Get(object parent,string key)
        {
            object value;
            var map=parent as Dictionary<string,object>;
            return map!=null && map.TryGetValue(key,out value)?value:null;
        }
        static string Field(object parent,string key) {return Convert.ToString(Get(parent,key),CultureInfo.InvariantCulture)??"";}
        static string Headers(object message)
        {
            var sb=new StringBuilder();
            foreach(var pair in Get(message,"headers") as object[] ?? new object[0])
            {
                string name=Field(pair,"name");
                sb.AppendLine(name+": "+Field(pair,"value"));
                if (sb.Length>CaptureLimits.Headers) return "[头部超过 1 Mi 字符，省略]";
            }
            return sb.ToString();
        }
        static string Body(object body)
        {
            if (Get(body,"omitted") is true) return "[大文件、流式传输或非文本内容，省略正文]";
            string text=Field(body,"text");
            if (Field(body,"encoding")=="base64") {
                if(text.Length>2*CaptureText.Limit) return "[大文件已略过]";
                try {text=Encoding.UTF8.GetString(Convert.FromBase64String(text));}
                catch(FormatException) {return "[无效的 Base64]";}
            }
            return CaptureText.Body(text);
        }
        internal static Record Parse(object e, int pid)
        {
            var req=Get(e,"request");
            var res=Get(e,"response");
            if(req==null) throw new InvalidDataException("缺少 request 字段。");
            return new Record {
                Time=Field(e,"startedDateTime"),Source=pid==0?"HAR":"实时",Pid=pid,
                Url=Field(req,"url"),Method=Field(req,"method"),
                Status=Field(res,"status"),Duration=Field(e,"time")+" ms",
                RequestHeaders=Headers(req), ResponseHeaders=Headers(res),
                RequestBody=Body(Get(req,"postData")),ResponseBody=Body(Get(res,"content")),
                Note=pid==0?"来自导入文件。HAR 未提供的内容无法还原。":"仅限选定进程。记录保留原始字段值。"
            };
        }
        internal static List<Record> Read(string path)
        {
            using (var file=File.OpenRead(path))
            using (var reader=new StreamReader(file))
            {
                if(file.Length>CaptureLimits.HarBytes) throw new InvalidDataException("请导入不超过 256 MiB 的 HAR。");
                var js=new JavaScriptSerializer {MaxJsonLength=CaptureLimits.HarBytes,RecursionLimit=64};
                var entries=Get(Get(js.DeserializeObject(reader.ReadToEnd()),"log"),"entries") as object[];
                if(entries==null) throw new InvalidDataException("未找到 HAR 请求列表。");
                var records=new List<Record>();
                int total=0;
                foreach(var e in entries)
                {
                    var r=Parse(e,0);
                    total+=r.Size;
                    if(total>CaptureLimits.RetainedCharacters || records.Count>=CaptureLimits.Records) throw new InvalidDataException("记录过多，请先在浏览器中筛选后导出。");
                    records.Add(r);
                }
                return records;
            }
        }
    }
}
