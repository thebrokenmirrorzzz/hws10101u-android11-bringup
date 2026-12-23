param(
    [string]$Port = 'COM3',
    [int]$Baud = 115200,
    [int]$Seconds = 5400,
    [string]$Out = 'C:\Users\guduy\Documents\MyProject\MediaPad 10 FHD s10-101u\capture-listen.txt'
)
# hws10101u: robust serial listener that survives device reboot / USB
# re-enumeration.  Waits for the port to appear, streams while it is there and
# reopens when it vanishes.  Never calls SerialPort.Close(): on a vanished port
# Close() can block forever and leave the process holding the port (that wedged
# COM3 several times).  A stale object is abandoned instead.
$ErrorActionPreference = 'Continue'
$fs = [System.IO.File]::Open($Out, 'Append', 'Write', 'ReadWrite')
$sw = New-Object System.IO.StreamWriter $fs
$sw.AutoFlush = $true
$end = (Get-Date).AddSeconds($Seconds)
$sp = $null
$total = 0
$sw.Write("`r`n=== listener start $(Get-Date -Format 'HH:mm:ss') port=$Port seconds=$Seconds ===`r`n")
$lastOpen = $false
while ((Get-Date) -lt $end) {
    if ($null -eq $sp) {
        if ([System.IO.Ports.SerialPort]::GetPortNames() -contains $Port) {
            try {
                $sp = New-Object System.IO.Ports.SerialPort $Port, $Baud, 'None', 8, 'One'
                $sp.ReadTimeout = 500
                $sp.DtrEnable = $false
                $sp.RtsEnable = $false
                $sp.Open()
                $sw.Write("=== port open $(Get-Date -Format 'HH:mm:ss') ===`r`n")
                $lastOpen = $true
            } catch {
                $sp = $null
                if ($lastOpen) {
                    $sw.Write("=== open failed: $($_.Exception.Message) ===`r`n")
                    $lastOpen = $false
                }
                Start-Sleep -Milliseconds 1000
            }
        } else {
            if ($lastOpen) {
                $sw.Write("=== port gone $(Get-Date -Format 'HH:mm:ss') ===`r`n")
                $lastOpen = $false
            }
            Start-Sleep -Milliseconds 1000
        }
    } else {
        try {
            $s = $sp.ReadExisting()
            if ($s.Length -gt 0) { $sw.Write($s); $total += $s.Length }
        } catch {
            # Device rebooted / re-enumerated: drop the object and wait for the
            # port to come back.  Do not Dispose/Close a vanished handle.
            $sw.Write("=== read error, reopening: $($_.Exception.Message) ===`r`n")
            $sp = $null
            Start-Sleep -Milliseconds 1000
        }
    }
    Start-Sleep -Milliseconds 100
}
$sw.Write("=== listener stop $(Get-Date -Format 'HH:mm:ss') chars=$total ===`r`n")
$sw.Flush()
"listener captured $total chars to $Out"
[Environment]::Exit(0)
