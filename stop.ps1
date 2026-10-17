# Штатно закрыть TahoeShell (как «Выйти» в трее): панель задач Windows вернётся.
Add-Type -Namespace TahoeStop -Name W -MemberDefinition @'
[DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr FindWindow(string c, string n);
[DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
'@
$h = [TahoeStop.W]::FindWindow('TahoeShell.App', $null)
if ($h -ne [IntPtr]::Zero) {
    [TahoeStop.W]::PostMessage($h, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null
    for ($i = 0; $i -lt 50 -and (Get-Process TahoeShell -ErrorAction SilentlyContinue); $i++) { Start-Sleep -Milliseconds 100 }
}
Get-Process TahoeShell -ErrorAction SilentlyContinue | Stop-Process -Force
