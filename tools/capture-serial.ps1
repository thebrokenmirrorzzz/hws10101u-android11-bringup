param(
    [string]$Port = 'COM3',
    [int]$Baud = 115200,
    [int]$Seconds = 240,
    [string]$Out = 'C:\Users\guduy\Documents\MyProject\MediaPad 10 FHD s10-101u\capture-v296.txt'
)
$ErrorActionPreference = 'Stop'
$sp = New-Object System.IO.Ports.SerialPort $Port, $Baud, 'None', 8, 'One'
$sp.ReadTimeout = 1000
$sp.DtrEnable = $false
$sp.RtsEnable = $false
$sp.Open()
$fs = [System.IO.File]::Open($Out, 'Append', 'Write', 'ReadWrite')
$sw = New-Object System.IO.StreamWriter $fs
$sw.AutoFlush = $true
$end = (Get-Date).AddSeconds($Seconds)
$total = 0
while ((Get-Date) -lt $end) {
    try {
        $s = $sp.ReadExisting()
        if ($s.Length -gt 0) { $sw.Write($s); $total += $s.Length }
    } catch {}
    Start-Sleep -Milliseconds 100
}
# hws10101u: do NOT call SerialPort.Close() here.  When the device reboots mid
# capture the COM port disappears and Close() blocks forever, leaving the
# process (and the port handle) behind - that wedged COM3 several times.
# Flush the file and exit; the OS releases the port handle on process exit.
$sw.Flush()
"captured $total chars to $Out"
[Environment]::Exit(0)
