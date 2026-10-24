# Штатно закрыть TahoeShell (как «Выйти» в трее): панель задач Windows вернётся.
# Окно ищем и перебором (EnumWindows): из «песочниц» (задание с ограничением UI) FindWindow чужие окна не находит,
# и тогда TahoeShell завершался силой — без возврата панели задач и значков трея
Add-Type -TypeDefinition @'
using System;
using System.Text;
using System.Runtime.InteropServices;
namespace TahoeStop {
    public static class W2 {
        public delegate bool EnumProc(IntPtr h, IntPtr p);
        [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr FindWindow(string c, string n);
        [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
        [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc f, IntPtr p);
        [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassName(IntPtr h, StringBuilder s, int n);
        public static IntPtr Find(string cls) {
            IntPtr h = FindWindow(cls, null);
            if (h != IntPtr.Zero) return h;
            EnumWindows((w, p) => {
                var sb = new StringBuilder(64);
                GetClassName(w, sb, sb.Capacity);
                if (sb.ToString() != cls) return true;
                h = w;
                return false;
            }, IntPtr.Zero);
            return h;
        }
    }
}
'@
$h = [TahoeStop.W2]::Find('TahoeShell.App')
if ($h -ne [IntPtr]::Zero) {
    [TahoeStop.W2]::PostMessage($h, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
    for ($i = 0; $i -lt 50 -and (Get-Process TahoeShell -ErrorAction SilentlyContinue); $i++) { Start-Sleep -Milliseconds 100 }
}
Get-Process TahoeShell -ErrorAction SilentlyContinue | Stop-Process -Force
