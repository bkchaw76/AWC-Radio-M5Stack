# Windows PowerShell 5.1. Never pass a password or key on the command line.
[CmdletBinding(DefaultParameterSetName='Import')]
param(
    [Parameter(Position=0)][ValidatePattern('^COM[1-9][0-9]*$')][string]$Port,
    [Parameter(Mandatory, Position=1, ParameterSetName='Import')]
    [Alias('Path','Profile')][string]$ConfigFile,
    [Parameter(ParameterSetName='Import')][string]$SSID,
    [Parameter(ParameterSetName='Import')][switch]$OpenNetwork,
    [Parameter(Mandatory,ParameterSetName='Delete')][switch]$Delete,
    [Parameter(Mandatory,ParameterSetName='Test')][switch]$Test
)
Set-StrictMode -Version Latest
$ErrorActionPreference='Stop'
$VerbosePreference='SilentlyContinue'
$DebugPreference='SilentlyContinue'

function Get-WgCrc32([byte[]]$Buffer) {
    [uint32]$v=[uint32]::MaxValue
    foreach ($b in $Buffer) {
        $v=$v -bxor [uint32]$b
        for ($j=0;$j -lt 8;$j++) {
            if ($v -band 1) { $v=($v -shr 1) -bxor [uint32]3988292384 }
            else { $v=$v -shr 1 }
        }
    }
    return ([uint32]($v -bxor [uint32]::MaxValue)).ToString('X8')
}
function Get-WgPort {
    $ports=@([System.IO.Ports.SerialPort]::GetPortNames())
    if (!$ports.Count) { throw 'No serial device found. Connect the Core2 over USB.' }
    $identified=@()
    try {
        $identified=@(Get-CimInstance Win32_SerialPort | Where-Object {
            $_.PNPDeviceID -match 'VID_(10C4&PID_EA60|1A86&PID_(7523|55D4))' -and
            $_.DeviceID -in $ports
        } | Select-Object -ExpandProperty DeviceID)
    } catch { $identified=@() }
    if ($identified.Count -eq 1) { return $identified[0] }
    if ($ports.Count -eq 1) { return $ports[0] }
    throw ('Select -Port explicitly. Available ports include '+($ports -join ', '))
}
function Read-WgReply([int]$TimeoutMs) {
    $clock=[Diagnostics.Stopwatch]::StartNew()
    while ($clock.ElapsedMilliseconds -lt $TimeoutMs) {
        try { $line=$uart.ReadLine().TrimEnd([char]13) }
        catch [TimeoutException] { continue }
        if ($line -cmatch '^\[WG (MEM|OWN|HTTP)\] (?:[a-z-]+ )?(?:[a-z_]+=(?:[0-9]+|PASS|FAIL|wg0) ?)+$' -or
            $line -cmatch '^\[WG\] handshake=(?:authenticated|failed) (?:attempts=[0-9]+ )?elapsed_ms=[0-9]+$' -or
            $line -cmatch '^\[WG\] protocol=[0-9]+ crypto=[0-9]+ packet_storage=[0-9]+ wire=[0-9]+$') {
            Write-Host $line
        }
        if ($line.StartsWith($prefix,[StringComparison]::Ordinal)) {
            return $line.Substring($prefix.Length)
        }
    }
    return ''
}
function Stop-WgTransfer([string]$Reply) {
    # Translate only known codes. Do not print arbitrary serial data.
    switch -Regex ($Reply) {
        '^ERROR CRC$' { throw 'CRC mismatch. No profile was committed.' }
        '^ERROR TIMEOUT$' { throw 'Transfer expired. No profile was committed.' }
        '^ERROR NVS' { throw 'NVS write or readback failed. Verify the saved profile with -Test.' }
        '^ERROR NO_PSRAM$' { throw 'Insufficient PSRAM. No profile was committed.' }
        '^ERROR Unsupported' { throw 'Unsupported directive. Remove DNS, scripts and any options outside the WG.01 subset.' }
        '^ERROR (AllowedIPs|One IPv4|Invalid IPv4|Invalid tunnel|Invalid settings)' { throw 'Check IPv4 Address and the single home AllowedIPs route covering 192.168.8.8.' }
        '^ERROR (Invalid 32|Invalid peer)' { throw 'Invalid WireGuard key pair or peer key.' }
        '^ERROR (Endpoint|Invalid endpoint)' { throw 'Invalid IPv4 or DNS endpoint and port.' }
        '^ERROR Invalid Persistent' { throw 'Invalid PersistentKeepalive interval.' }
        '^ERROR ' { throw 'Profile rejected. Check file size, required fields, sections, duplicates and Wi-Fi settings.' }
        default { throw 'No matching acknowledgement. Check the USB cable and run -Test before repeating an import.' }
    }
}
function Show-WgResult {
    $clock=[Diagnostics.Stopwatch]::StartNew()
    $handshake=$false
    while($clock.Elapsed.TotalSeconds -lt 140) {
        $reply=Read-WgReply 2500
        switch ($reply) {
            'PROFILE MISSING' { throw 'No valid stored profile.' }
            'NETWORK FAILED' { throw 'Wi-Fi, time sync or endpoint setup failed. Handshake was not attempted.' }
            'INIT FAILED' { throw 'WireGuard initialization failed.' }
            'HANDSHAKE OK' { $handshake=$true; Write-Host 'WireGuard handshake authenticated.' }
            'HANDSHAKE FAILED' { throw 'WireGuard handshake failed. The saved profile was retained.' }
            'HTTP OK' { Write-Host 'Radio HTTP transfer succeeded through WireGuard.' }
            'HTTP FAILED' { throw 'HTTP transfer failed after the handshake. Check home routing, firewall and port 8088.' }
            'DONE RESET_REQUIRED' { throw 'Previous cleanup was incomplete. Use the physical reset button.' }
            'DONE PASS' { if ($handshake) { return } else { throw 'Missing handshake confirmation.' } }
            'DONE FAILED' { throw 'Probe stopped. Review the Core2 diagnostics.' }
        }
    }
    throw 'No final probe status. A saved profile survives a timeout.'
}

$frame=$null
$secret=$null
$uart=$null
try {
    if (!$Port) { $Port=Get-WgPort }
    if ($PSCmdlet.ParameterSetName -eq 'Import') {
        $file=Get-Item -LiteralPath $ConfigFile -ErrorAction Stop
        if ($file.Extension -ine '.conf' -or $file.Length -lt 1 -or $file.Length -gt 4096) {
            throw 'Choose a WireGuard .conf of 1 to 4096 bytes.'
        }
        if (!$SSID) { $SSID=Read-Host '2.4 GHz Wi-Fi name or iPhone hotspot name' }
        $name=[Text.Encoding]::UTF8.GetBytes($SSID)
        if ($name.Length -lt 1 -or $name.Length -gt 32) { throw 'SSID must be 1 to 32 UTF-8 bytes.' }
        $frame=[byte[]]::new(97+$file.Length)
        $name.CopyTo($frame,0)
        if (!$OpenNetwork) {
            $secret=Read-Host -AsSecureString 'Wi-Fi or hotspot password'
            $ptr=[Runtime.InteropServices.Marshal]::SecureStringToBSTR($secret)
            $chars=[char[]]::new($secret.Length)
            try {
                [Runtime.InteropServices.Marshal]::Copy($ptr,$chars,0,$chars.Length)
                $n=[Text.Encoding]::UTF8.GetByteCount($chars)
                if ($n -lt 8 -or $n -gt 63) { throw 'Use 8 to 63 UTF-8 bytes or specify -OpenNetwork.' }
                [void][Text.Encoding]::UTF8.GetBytes($chars,0,$chars.Length,$frame,33)
            } finally {
                [Array]::Clear($chars,0,$chars.Length)
                [Runtime.InteropServices.Marshal]::ZeroFreeBSTR($ptr)
            }
        }
        $stream=[IO.File]::OpenRead($file.FullName)
        try {
            $pos=97
            while($pos -lt $frame.Length) {
                $n=$stream.Read($frame,$pos,$frame.Length-$pos)
                if (!$n) { throw 'Input file changed during import.' }
                $pos+=$n
            }
            if($stream.ReadByte() -ne -1) { throw 'Input file changed during import.' }
        } finally { $stream.Dispose() }
        $crc=Get-WgCrc32 $frame
    }
    if ($Delete -and (Read-Host 'Type DELETE to remove only the WG.01 profile and Wi-Fi settings') -cne 'DELETE') {return}
    $uart=[IO.Ports.SerialPort]::new($Port,115200,[IO.Ports.Parity]::None,8,[IO.Ports.StopBits]::One)
    $uart.Handshake=[IO.Ports.Handshake]::None
    $uart.DtrEnable=$false
    $uart.RtsEnable=$false
    $uart.ReadTimeout=350
    $uart.WriteTimeout=1500
    $uart.Open()
    Write-Host "Waiting for WG.01 on $Port at 115200. An existing probe may be finishing."
    $prefix=""
    $ready=$false
    $clock=[Diagnostics.Stopwatch]::StartNew()
    while ($clock.Elapsed.TotalSeconds -lt 130) {
        $id=[Guid]::NewGuid().ToString('N').Substring(0,8).ToUpperInvariant()
        $prefix="WG01 $id "
        $uart.WriteLine($prefix+'HELLO')
        if ((Read-WgReply 2000) -eq 'READY 1') { $ready=$true; break }
    }
    if (!$ready) { throw 'WG.01 did not respond. Close other monitors and confirm normal firmware mode.' }
    if ($Delete) {
        $uart.WriteLine($prefix+'DELETE')
        if ((Read-WgReply 6000) -ne 'PROFILE DELETED') { throw 'Deletion not confirmed.' }
        Write-Host 'WG.01 profile deleted.'
    } else {
        if ($Test) { $uart.WriteLine($prefix+'TEST') }
        else {
            $uart.WriteLine($prefix+'PUT '+$frame.Length+' '+$crc)
            for ($offset=0;$offset -lt $frame.Length;$offset+=128) {
                $reply=Read-WgReply 5000
                if ($reply -ne "ACK $offset") { Stop-WgTransfer $reply }
                $uart.Write($frame,$offset,[Math]::Min(128,$frame.Length-$offset))
            }
            $reply=Read-WgReply 10000
            if ($reply -ne 'PROFILE SAVED') { Stop-WgTransfer $reply }
            Write-Host 'Profile validated, saved to NVS and read back successfully.'
        }
        Show-WgResult
    }
} finally {
    if ($null -ne $frame) { [Array]::Clear($frame,0,$frame.Length) }
    if ($null -ne $secret) { $secret.Dispose() }
    if ($null -ne $uart) { $uart.Dispose() }
}
