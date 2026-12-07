# Talks to `lily.exe mcp` over stdio in a scratch folder and checks the answers.
# It copies the exe next to a made up meeting file, so it never touches your own meetings.
# Usage: .\test-mcp.ps1
$ErrorActionPreference = 'Stop'
$exe = Join-Path $PSScriptRoot 'lily.exe'
if (-not (Test-Path $exe)) { throw "build lily.exe first" }
$d = Join-Path ([IO.Path]::GetTempPath()) "lily-mcp-test-$([guid]::NewGuid().ToString('N').Substring(0,8))"
New-Item -ItemType Directory "$d\meetings" | Out-Null
try {
    Copy-Item $exe $d
    $md = "Meeting 20261208-101500`n`n## Transcript`n[00:05] you: hello team welcome`n[02:00] them: now the budget`n`n## Chapters`n- [00:05] Hello team welcome`n- [02:00] Now the budget`n`n## Notes`nPossible action items (keyword match):`n"
    [IO.File]::WriteAllText("$d\meetings\meeting-20261208-101500.md", $md)
    $id = 'meeting-20261208-101500'
    $msgs = @(
        '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{}}',
        '{"jsonrpc":"2.0","id":2,"method":"tools/list"}',
        "{`"jsonrpc`":`"2.0`",`"id`":3,`"method`":`"tools/call`",`"params`":{`"name`":`"get_chapters`",`"arguments`":{`"id`":`"$id`"}}}",
        "{`"jsonrpc`":`"2.0`",`"id`":4,`"method`":`"tools/call`",`"params`":{`"name`":`"set_summary`",`"arguments`":{`"id`":`"$id`",`"summary`":`"Welcome, then the budget.`"}}}",
        "{`"jsonrpc`":`"2.0`",`"id`":5,`"method`":`"tools/call`",`"params`":{`"name`":`"get_meeting_notes`",`"arguments`":{`"id`":`"$id`"}}}",
        '{"jsonrpc":"2.0","id":6,"method":"tools/call","params":{"name":"set_summary","arguments":{"id":"nope","summary":"x"}}}'
    )
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = "$d\lily.exe"; $psi.Arguments = 'mcp'
    $psi.RedirectStandardInput = $true; $psi.RedirectStandardOutput = $true
    $psi.UseShellExecute = $false; $psi.CreateNoWindow = $true
    $p = [Diagnostics.Process]::Start($psi)
    $p.StandardInput.Write(($msgs -join "`n") + "`n"); $p.StandardInput.Close()
    $out = $p.StandardOutput.ReadToEnd(); $p.WaitForExit()
    $r = @{}
    foreach ($l in ($out -split "`n" | Where-Object { $_.Trim() })) { $j = $l | ConvertFrom-Json; $r[[int]$j.id] = $j }

    $failed = 0
    function Check($name, $ok) { if ($ok) { Write-Host "pass  $name" } else { Write-Host "FAIL  $name"; $script:failed++ } }
    Check 'initialize answers' ($r[1].result.serverInfo.name -eq 'lily')
    $names = $r[2].result.tools | ForEach-Object { $_.name }
    Check 'tools include get_chapters and set_summary' (($names -contains 'get_chapters') -and ($names -contains 'set_summary'))
    $ch = $r[3].result.structuredContent.chapters
    Check 'chapters are parsed with times and titles' ($ch.Count -eq 2 -and $ch[0].time -eq '00:05' -and $ch[1].title -eq 'Now the budget')
    Check 'set_summary reports it saved' ($r[4].result.structuredContent.saved -eq $true)
    Check 'the summary is in the file' ((Get-Content "$d\meetings\$id.md" -Raw) -match '## Summary\r?\nWelcome, then the budget\.')
    Check 'notes now carry the summary' ($r[5].result.structuredContent.summary -eq 'Welcome, then the budget.')
    Check 'an unknown meeting is an error' ($null -ne $r[6].error)
    if ($failed) { exit 1 }
    Write-Host "`nmcp test: all passed"
} finally {
    Remove-Item $d -Recurse -Force -ErrorAction SilentlyContinue
}
