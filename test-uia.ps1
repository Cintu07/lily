# Reads the settings window the way a screen reader does, through UI Automation, and drives it.
# It starts lily.exe --ui-hold, which keeps the real window alive far outside every monitor with
# a scratch config, so nothing shows on your desktop and your settings are not touched.
# Usage: .\test-uia.ps1
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes
$AE = [Windows.Automation.AutomationElement]
$exe = Join-Path $PSScriptRoot 'lily.exe'
if (-not (Test-Path $exe)) { throw "build lily.exe first" }
$p = Start-Process $exe -ArgumentList '--ui-hold=40' -PassThru
$failed = 0
function Check($name, $ok) { if ($ok) { Write-Host "pass  $name" } else { Write-Host "FAIL  $name"; $script:failed++ } }
function Find($win, $name, $type = $null) {
    $c = New-Object Windows.Automation.PropertyCondition($AE::NameProperty, $name)
    if ($type) { $c = New-Object Windows.Automation.AndCondition($c, (New-Object Windows.Automation.PropertyCondition($AE::ControlTypeProperty, $type))) }
    # the window repaints on its own schedule, so look again for a couple of seconds before giving up
    for ($i = 0; $i -lt 14; $i++) {
        $r = $win.FindFirst('Descendants', $c)
        if ($r) { return $r }
        Start-Sleep -Milliseconds 150
    }
    return $null
}
try {
    Start-Sleep -Seconds 3
    $win = $null
    for ($i = 0; $i -lt 20 -and -not $win; $i++) {
        $cond = New-Object Windows.Automation.PropertyCondition($AE::ProcessIdProperty, $p.Id)
        $win = $AE::RootElement.FindFirst('Children', $cond)
        if (-not $win) { Start-Sleep -Milliseconds 300 }
    }
    Check 'the window is found by process' ($null -ne $win)
    Check 'the window is named lily' ($win.Current.Name -eq 'lily')
    $all = $win.FindAll('Descendants', [Windows.Automation.Condition]::TrueCondition)
    Check 'it exposes many elements' ($all.Count -gt 12)
    $names = @(); foreach ($e in $all) { $names += $e.Current.Name }
    foreach ($n in 'General', 'Output', 'History', 'Meetings', 'Annotate', 'Engines', 'Labs') {
        Check "sidebar item $n is a tab" ($null -ne (Find $win $n ([Windows.Automation.ControlType]::TabItem)))
    }
    Check 'the page title is read out' (($names | Where-Object { $_ -like 'General. *' }).Count -ge 1)

    $out = Find $win 'Output' ([Windows.Automation.ControlType]::TabItem)
    $out.GetCurrentPattern([Windows.Automation.SelectionItemPattern]::Pattern).Select()
    Start-Sleep -Milliseconds 700
    $cb = Find $win 'Remove filler words' ([Windows.Automation.ControlType]::CheckBox)
    Check 'selecting a tab opens its page' ($null -ne $cb)
    if ($cb) {
        $tp = $cb.GetCurrentPattern([Windows.Automation.TogglePattern]::Pattern)
        $before = $tp.Current.ToggleState
        $tp.Toggle()
        Start-Sleep -Milliseconds 700
        $cb = Find $win 'Remove filler words' ([Windows.Automation.ControlType]::CheckBox)
        $after = $cb.GetCurrentPattern([Windows.Automation.TogglePattern]::Pattern).Current.ToggleState
        Check 'toggling through automation flips the setting' ($before -ne $after)
        Check 'a switch carries its help text' ($cb.Current.HelpText.Length -gt 5)
        $r = $cb.Current.BoundingRectangle
        Check 'elements report a real size' ($r.Width -gt 40 -and $r.Height -gt 20)
    }
    Check 'a text box below the fold is still exposed' ($null -ne (Find $win 'Script step command' ([Windows.Automation.ControlType]::Edit)))
    $below = Find $win 'Grammar, Basic' ([Windows.Automation.ControlType]::Button)
    Check 'so is a dropdown row below the fold' ($null -ne $below)
    $gen = Find $win 'General' ([Windows.Automation.ControlType]::TabItem)
    $gen.GetCurrentPattern([Windows.Automation.SelectionItemPattern]::Pattern).Select()
    Start-Sleep -Milliseconds 700
    $dd = Find $win 'Shortcut mode, Hold to talk' ([Windows.Automation.ControlType]::Button)
    Check 'a dropdown row reads its title and value' ($null -ne $dd)
    if ($dd) {
        $dd.GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke()
        Start-Sleep -Milliseconds 600
        $item = Find $win 'Tap to start and stop' ([Windows.Automation.ControlType]::ListItem)
        Check 'invoking it opens a list of choices' ($null -ne $item)
        if ($item) {
            Check 'the current choice is marked selected' ((Find $win 'Hold to talk' ([Windows.Automation.ControlType]::ListItem)).GetCurrentPattern([Windows.Automation.SelectionItemPattern]::Pattern).Current.IsSelected)
            $item.GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke()
            Start-Sleep -Milliseconds 600
            Check 'choosing one applies it' ($null -ne (Find $win 'Shortcut mode, Tap to start and stop' ([Windows.Automation.ControlType]::Button)))
        }
    }

    $hist = Find $win 'History' ([Windows.Automation.ControlType]::TabItem)
    $hist.GetCurrentPattern([Windows.Automation.SelectionItemPattern]::Pattern).Select()
    Start-Sleep -Milliseconds 800
    $items = @()
    for ($i = 0; $i -lt 20 -and @($items | Where-Object { $_.Current.Name -like '*second one*chrome*' }).Count -eq 0; $i++) {
        $items = $win.FindAll('Descendants', (New-Object Windows.Automation.PropertyCondition($AE::ControlTypeProperty, [Windows.Automation.ControlType]::ListItem)))
        if (@($items | Where-Object { $_.Current.Name -like '*second one*chrome*' }).Count -eq 0) { Start-Sleep -Milliseconds 150 }
    }
    if (@($items).Count -lt 2) {
        Write-Host '--- history page did not list its entries, the tree holds:'
        foreach ($e in $win.FindAll('Descendants', [Windows.Automation.Condition]::TrueCondition)) { Write-Host ('    [{0}] {1}' -f $e.Current.ControlType.ProgrammaticName, $e.Current.Name) }
    }
    Check 'the search box is named' ($null -ne (Find $win 'Search history' ([Windows.Automation.ControlType]::Edit)))
    Check 'history entries are list items' (@($items).Count -ge 2)
    Check 'a list item reads its text, app and age' (($items | Where-Object { $_.Current.Name -like '*second one*chrome*' }).Count -eq 1)
    if ($failed) { Write-Host "`nuia test: $failed failed"; exit 1 }
    Write-Host "`nuia test: all passed"
} finally {
    if (-not $p.HasExited) { Stop-Process $p -Force }
}
