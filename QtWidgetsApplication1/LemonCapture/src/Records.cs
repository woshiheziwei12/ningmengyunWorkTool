using System;
using System.Collections;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Text;
using System.Web;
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

    internal static class SafeText
    {
        internal const string Hidden = "[已隐藏]";
        internal const int Limit = 128 * 1024;
        static readonly string[] Secrets = {"cookie","authorization","auth","token","password","passwd","pwd","secret","session","signature","apikey","accesskey","privatekey","credential","ticket","验证码","密码","口令","密钥","令牌","手机","身份证","phone","mobile","email","idcard","bearer","csrf","xsrf","jwt","captcha"};
        internal static bool Sensitive(string name)
        {
            var key = name.ToLowerInvariant().Replace("-","").Replace("_","").Replace(" ","");
            if (key=="key" || key=="code" || key=="sign" || key=="sid" || key=="pswd" || key=="otp") return true;
            foreach (var s in Secrets) if (key.Contains(s)) return true;
            return false;
        }
        internal static string Header(string name,string value)
        {
            switch(name.ToLowerInvariant())
            {
                case "content-type": case "content-length": case "accept": case "accept-encoding":
                case "date": case "content-encoding": case "cache-control": case "connection":
                case "server": case "host": case "user-agent": case "transfer-encoding":
                case "accept-language": case "content-language": case "vary":
                case "request-id": case "x-request-id": case "trace-id": case "x-trace-id":
                case "traceparent": case "x-correlation-id": case "x-client-version":
                case "x-app-version": case "x-api-version": case "content-range": case "range":
                case "retry-after": case "accept-ranges": case "allow": case "last-modified":
                case "expires": case "age": case "access-control-allow-methods":
                    return value;
                case "referer": case "location": case "origin": return Url(value);
                default: return Hidden;
            }
        }
        static string Pairs(string input)
        {
            var pairs = input.Split('&');
            for (int i=0;i<pairs.Length;i++)
            {
                int eq = pairs[i].IndexOf('=');
                if (eq < 0) { pairs[i]=Hidden; continue; }
                string key = pairs[i].Substring(0,eq);
                if (Sensitive(HttpUtility.UrlDecode(key))) pairs[i]=key+"="+Hidden;
            }
            return string.Join("&",pairs);
        }
        internal static string Url(string input)
        {
            Uri u;
            if (!Uri.TryCreate(input,UriKind.Absolute,out u) || (u.Scheme!="http" && u.Scheme!="https")) return "[无有效 HTTP 地址]";
            return u.Scheme+"://"+u.Authority+u.AbsolutePath+(u.Query.Length>1?"?"+Pairs(u.Query.Substring(1)):"");
        }
        static object Scrub(object data)
        {
            var obj=data as Dictionary<string,object>;
            if (obj!=null)
                foreach (var key in new List<string>(obj.Keys))
                {
                    // Keep numeric application status codes alongside their message.
                    bool status=key.Equals("code",StringComparison.OrdinalIgnoreCase)
                        && (obj.ContainsKey("message") || obj.ContainsKey("msg"))
                        && obj[key] is int && (int)obj[key]>=-999 && (int)obj[key]<=999;
                    obj[key]=!status && Sensitive(key)?Hidden:Scrub(obj[key]);
                }
            var list=data as IList;
            if (list!=null)
                for (int i=0;i<list.Count;i++) list[i]=Scrub(list[i]);
            return data;
        }
        static string Format(string json)
        {
            var b=new StringBuilder();
            bool literal=false,escape=false;
            int level=0;
            foreach(char c in json)
            {
                if (literal) {
                    b.Append(c);
                    if (!escape && c=='"') literal=false;
                    escape=!escape && c=='\\';
                } else if (c=='"') {literal=true;b.Append(c);}
                else if (c=='{' || c=='[') b.Append(c).AppendLine().Append(' ',++level*2);
                else if (c=='}' || c==']') b.AppendLine().Append(' ',--level*2).Append(c);
                else if (c==',') b.Append(c).AppendLine().Append(' ',level*2);
                else if (c==':') b.Append(": ");
                else b.Append(c);
                if (b.Length>Limit*3) return json;
            }
            return b.ToString();
        }
        internal static string Body(string text,string mime)
        {
            if (string.IsNullOrWhiteSpace(text)) return "";
            if (text.Length>Limit) return "[超过 128 KiB，省略正文]";
            if (mime.StartsWith("application/x-www-form-urlencoded",StringComparison.OrdinalIgnoreCase))
                return Pairs(text);
            var trim=text.TrimStart();
            if (trim.StartsWith("{") || trim.StartsWith("["))
            {
                try {
                    var js=new JavaScriptSerializer { RecursionLimit=40, MaxJsonLength=Limit*2 };
                    return Format(js.Serialize(Scrub(js.DeserializeObject(text))));
                } catch (Exception) {return "[JSON 不完整或过于复杂，省略正文]";}
            }
            return "[仅预览 JSON 和表单，已略过其他正文]";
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
                sb.AppendLine(name+": "+SafeText.Header(name,Field(pair,"value")));
                if (sb.Length>32768) return "[请求头过长]";
            }
            return sb.ToString();
        }
        static string Body(object body)
        {
            if (Get(body,"omitted") is true) return "[大文件、流式传输或非文本内容，省略正文]";
            string text=Field(body,"text");
            if (Field(body,"encoding")=="base64") {
                if(text.Length>2*SafeText.Limit) return "[大文件已略过]";
                try {text=Encoding.UTF8.GetString(Convert.FromBase64String(text));}
                catch(FormatException) {return "[无效的 Base64]";}
            }
            return SafeText.Body(text,Field(body,"mimeType"));
        }
        internal static Record Parse(object e, int pid)
        {
            var req=Get(e,"request");
            var res=Get(e,"response");
            if(req==null) throw new InvalidDataException("缺少 request 字段。");
            return new Record {
                Time=Field(e,"startedDateTime"),Source=pid==0?"HAR":"实时",Pid=pid,
                Url=SafeText.Url(Field(req,"url")),Method=Field(req,"method"),
                Status=Field(res,"status"),Duration=Field(e,"time")+" ms",
                RequestHeaders=Headers(req), ResponseHeaders=Headers(res),
                RequestBody=Body(Get(req,"postData")),ResponseBody=Body(Get(res,"content")),
                Note=pid==0?"来自导入文件。HAR 未提供的内容无法还原。":"仅限选定进程。敏感字段已按规则隐藏，分享前请检查业务数据。"
            };
        }
        internal static List<Record> Read(string path)
        {
            using (var file=File.OpenRead(path))
            using (var reader=new StreamReader(file))
            {
                if(file.Length>24*1024*1024) throw new InvalidDataException("请导入小于 24 MB 的 HAR。");
                var js=new JavaScriptSerializer {MaxJsonLength=24*1024*1024,RecursionLimit=64};
                var entries=Get(Get(js.DeserializeObject(reader.ReadToEnd()),"log"),"entries") as object[];
                if(entries==null) throw new InvalidDataException("未找到 HAR 请求列表。");
                var records=new List<Record>();
                int total=0;
                foreach(var e in entries)
                {
                    var r=Parse(e,0);
                    total+=r.Size;
                    if(total>8000000 || records.Count>=3000) throw new InvalidDataException("记录过多，请先在浏览器中筛选后导出。");
                    records.Add(r);
                }
                return records;
            }
        }
    }
}
