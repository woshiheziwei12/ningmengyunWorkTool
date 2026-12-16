using System;
using System.Runtime.InteropServices;
using System.Drawing;
using System.Windows.Forms;

namespace LemonCapture
{
    internal static class Windows
    {
        [DllImport("user32.dll")] internal static extern bool SetProcessDPIAware();
        [DllImport("user32.dll")] internal static extern bool DestroyIcon(IntPtr icon);
        [DllImport("user32.dll")] internal static extern IntPtr WindowFromPoint(Point pt);
        [DllImport("user32.dll")] internal static extern IntPtr GetAncestor(IntPtr hwnd, uint flags);
        [DllImport("user32.dll")] internal static extern int GetWindowThreadProcessId(IntPtr handle, out int pid);
        [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr handle, out RECT rect);
        [StructLayout(LayoutKind.Sequential)] struct RECT { internal int Left, Top, Right, Bottom; }
        internal static Rectangle Bounds(IntPtr hwnd)
        {
            RECT rect;
            return GetWindowRect(hwnd, out rect) ? Rectangle.FromLTRB(rect.Left, rect.Top, rect.Right, rect.Bottom) : Rectangle.Empty;
        }

    }

    // A click-through border keeps the picker from selecting its own highlight.
    internal sealed class Highlight : Form
    {
        [DllImport("user32.dll")] static extern bool ShowWindow(IntPtr hwnd, int command);
        const int SW_SHOWNOACTIVATE = 4;
        internal Highlight()
        {
            FormBorderStyle = FormBorderStyle.None;
            StartPosition = FormStartPosition.Manual;
            ShowInTaskbar = false;
            TopMost = true;
            BackColor = Color.FromArgb(248,85,67);
            Opacity = 0.96;
            // WinForms releases mouse capture while creating a top-level HWND.
            // Create the hidden border before the picker can start a drag.
            CreateHandle();
        }
        protected override bool ShowWithoutActivation { get { return true; } }
        protected override CreateParams CreateParams {
            get { var p = base.CreateParams; p.ExStyle |= 0x080800A0; return p; }
        }
        internal void Mark(Rectangle rect)
        {
            if (rect.Width<12 || rect.Height<12) { Hide(); return; }
            if (Visible && Bounds == rect) return;
            Bounds = rect;
            var r = new Region(ClientRectangle);
            r.Exclude(Rectangle.Inflate(ClientRectangle,-4,-4));
            Region = r;
            // Form.Show can focus the border even with ShowWithoutActivation.
            if (!Visible) ShowWindow(Handle, SW_SHOWNOACTIVATE);
        }
    }
}
