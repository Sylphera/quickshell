# Riceport: the dot's interactive shell setup, for the PowerShell that the dot's terminal profile opens
# (Windows Terminal profiles "Riceport foot" / "Riceport kitty", written by the terminal theme service).
#
# The dots set up their terminal in fish (~/.config/fish): a greeting and a starship prompt. Windows Terminal
# starts tabs with Windows' own environment, so the layer's paths come in as arguments first.
param(
	[string]$Root,
	[string]$LayerHome,
	[string]$Config,
	[string]$Cache
)

# UTF-8 both ways, as on Linux: the dot's prompt and greeting are full of symbols.
$utf8 = New-Object Text.UTF8Encoding $false
[Console]::OutputEncoding = $utf8
[Console]::InputEncoding = $utf8
$global:OutputEncoding = $utf8

$env:RICEPORT_ROOT = $Root
$env:HOME = $LayerHome
$env:XDG_CONFIG_HOME = $Config
$env:XDG_CACHE_HOME = $Cache
# The bridges first (starship, fastfetch find the dot's files through them); the layer's programs last, so
# they never shadow Windows commands but the dot's commands (uptime, free...) are still found.
$env:PATH = "$Root\riceport\bin;$env:PATH;$Root\ucrt64\bin;$Root\usr\bin"

$fishConfig = Join-Path $Config 'fish\config.fish'
$greeting = Join-Path $Config 'fish\functions\fish_greeting.fish'
$fish = Join-Path $Root 'usr\bin\fish.exe'
$hasConfig = Test-Path -LiteralPath $fishConfig
$global:E = [char]27

# The dot's colours: its fish config prints a file of colour sequences (the whole palette, beyond the 16 colours
# a Windows Terminal scheme holds). Print it too, and again whenever the dot rewrites it, as the dot pushes new
# colours into every open terminal on Linux.
$global:RiceportSequences = @()
if ($hasConfig) {
	foreach ($match in (Select-String -LiteralPath $fishConfig -Pattern 'cat\s+(\S*sequences\.txt)' -AllMatches).Matches) {
		$path = $match.Groups[1].Value -replace '^~', $LayerHome -replace '^\$HOME', $LayerHome
		$global:RiceportSequences += [IO.Path]::GetFullPath(($path -replace '/', '\'))
	}
}
function global:Send-RiceportSequences {
	foreach ($file in $global:RiceportSequences) {
		if (Test-Path -LiteralPath $file) { [Console]::Out.Write([IO.File]::ReadAllText($file)) }
	}
}
Send-RiceportSequences
# One thread looks at the file's date twice a second, which costs next to nothing. Register-ObjectEvent looks
# tidier, but a PowerShell with an event registered keeps waking its whole engine to ask for it, in every open
# terminal; and FileSystemWatcher.WaitForChanged misses what happens between two waits.
$global:RiceportWatch = [PowerShell]::Create()
$null = $global:RiceportWatch.AddScript({
	param([string[]]$files, [int]$own)
	# A thread that is not in the background keeps "exit" from ending PowerShell.
	[Threading.Thread]::CurrentThread.IsBackground = $true
	$shown = @{}
	foreach ($file in $files) { $shown[$file] = [IO.File]::GetLastWriteTimeUtc($file) }
	$seen = $shown.Clone()
	# A terminal that dies without closing its tabs leaves its shells running with nobody to see them.
	$parent = (Get-CimInstance Win32_Process -Filter "ProcessId=$own").ParentProcessId
	$terminal = Get-Process -Id $parent -ErrorAction SilentlyContinue
	if ($null -ne $terminal -and $terminal.ProcessName -notlike 'WindowsTerminal*') { $terminal = $null }
	while ($true) {
		[Threading.Thread]::Sleep(500)
		if ($null -ne $terminal -and $terminal.HasExited) { [Environment]::Exit(0) }
		foreach ($file in $files) {
			$written = [IO.File]::GetLastWriteTimeUtc($file)
			# Twice the same: the dot rewrites it many times in a row.
			$settled = $written -eq $seen[$file]
			$seen[$file] = $written
			if (-not $settled -or $written -eq $shown[$file] -or -not [IO.File]::Exists($file)) { continue }
			try { $colours = [IO.File]::ReadAllText($file) } catch { continue }
			$shown[$file] = $written
			[Console]::Out.Write($colours)
		}
	}
}).AddArgument([string[]]$global:RiceportSequences).AddArgument($PID)
$null = $global:RiceportWatch.BeginInvoke()

# The dot's greeting, run by fish exactly as the dot wrote it.
if ((Test-Path -LiteralPath $greeting) -and (Test-Path -LiteralPath $fish)) {
	& $fish --no-config -c ("source '" + ($greeting -replace '\\', '/') + "'; fish_greeting")
}

# The dot's prompt, when its fish config uses starship.
if ($hasConfig -and (Select-String -LiteralPath $fishConfig -Pattern 'starship init' -Quiet) -and
	(Get-Command starship -ErrorAction SilentlyContinue)) {
	# starship's own setup (continuation prompt and the rest); the prompt itself is drawn below.
	Invoke-Expression (& starship init powershell --print-full-init | Out-String)
	# The prompt as fish draws it: starship gets what fish gives it (last command's duration, 0 before the first,
	# its status and the running jobs), and the dot's right_format goes at the end of the input line, which
	# starship's PowerShell prompt has no place for.
	function global:prompt {
		$ok = $global:?
		$code = $global:LASTEXITCODE
		$width = $Host.UI.RawUI.WindowSize.Width
		$last = Get-History -Count 1
		$duration = if ($last) { [math]::Round(($last.EndExecutionTime - $last.StartExecutionTime).TotalMilliseconds) } else { 0 }
		$status = if ($ok) { 0 } elseif ($code) { $code } else { 1 }
		$jobs = @(Get-Job -State Running -ErrorAction SilentlyContinue).Count
		$common = @("--terminal-width=$width", "--path=$($PWD.ProviderPath)", "--logical-path=$($PWD.Path)", "--jobs=$jobs")
		$left = (& starship prompt @common "--status=$status" "--cmd-duration=$duration" 2>$null | Out-String).TrimEnd("`r", "`n")
		$right = (& starship prompt --right @common "--status=$status" "--cmd-duration=$duration" 2>$null | Out-String).TrimEnd("`r", "`n")
		$global:LASTEXITCODE = $code
		$visible = ($right -replace '\x1b\[[0-9;?]*[A-Za-z]', '' -replace '\x1b\][^\x07]*\x07', '').Length
		if ($visible -eq 0 -or $visible -ge $width) { return $left }
		$lastLine = ($left -split "`n")[-1] -replace '\x1b\[[0-9;?]*[A-Za-z]', '' -replace '\x1b\][^\x07]*\x07', ''
		if ($lastLine.Length + $visible + 1 -ge $width) { return $left }
		return $left + "$E" + '7' + "$E[$($width - $visible + 1)G" + $right + "$E" + '8'
	}
}
