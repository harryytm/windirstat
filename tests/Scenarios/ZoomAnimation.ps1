$script:ZoomViews = @(
    @{ Id = 'rows'; Command = 'ID_VIEW_TREEMAP_ROWS'; Folder = 'alpha' }
    @{ Id = 'flame'; Command = 'ID_VIEW_FLAMEGRAPH'; Folder = 'alpha' }
    @{ Id = 'flame-scrollbar'; Command = 'ID_VIEW_FLAMEGRAPH'; Folder = 'shallow' }
    @{ Id = 'sunburst'; Command = 'ID_VIEW_SUNBURST'; Folder = 'alpha' }
)

function Start-ZoomApp {
    param($Root, [int] $Mode, [int] $Length = 1000, [string] $Command = 'ID_VIEW_TREEMAP_ROWS', [string] $Folder = 'alpha')
    Add-Cleanup 'Windows animation setting' { param($value) [void] [TestDesktop]::ClientAreaAnimation($value) } `
        @([TestDesktop]::ClientAreaAnimation($true))
    $app = Start-TestApp @($Root) -Settings @{ Options = @{
        GraphViewZoomAnimation = $Mode; GraphViewZoomAnimationLength = $Length
    } }
    $tree = Get-AppList $app -AllFiles
    Select-AppRows $app $tree @($Folder)
    Invoke-AppCommand $app $Command
    [TestDesktop]::ParkCursor($app.Window)
    return [pscustomobject]@{ App = $app; Tree = $tree; Graph = Get-GraphWindow $app; Length = $Length }
}

function Invoke-ZoomIn {
    param($Zoom)
    Invoke-AppCommand $Zoom.App 'ID_TREEMAP_ZOOMIN'
}

function Invoke-ZoomOut {
    param($Zoom)
    Invoke-AppCommand $Zoom.App 'ID_TREEMAP_ZOOMOUT'
}

function Wait-ZoomState {
    param($Zoom, [bool] $Zoomed, [string] $Because)
    Wait-Until { (Get-AppCommandState $Zoom.App 'ID_TREEMAP_ZOOMOUT').Enabled -eq $Zoomed } $Because | Out-Null
}

function Get-SettledZoomFrame {
    # Settle + wake fade can run up to 2.5x GraphViewZoomAnimationLength; wait for completion before checking stability.
    param($Zoom)
    Start-Sleep -Milliseconds ([int]($Zoom.Length * 2.5 + 150))
    return Get-StableFrame $Zoom.Graph
}

function Assert-ZoomAnimates {
    param($Zoom, [TestFrame] $Before, [switch] $Out)
    if ($Out) { Invoke-ZoomOut $Zoom; Wait-ZoomState $Zoom $false 'Zooming out clears zoom state' }
    else { Invoke-ZoomIn $Zoom; Wait-ZoomState $Zoom $true 'Zooming in activates zoom state' }
    Wait-Until { [TestDesktop]::Difference($Before, [TestDesktop]::Capture($Zoom.Graph)) -gt 0.01 } `
        'The graph starts to change' | Out-Null
    Start-Sleep -Milliseconds 100
    $during = [TestDesktop]::Capture($Zoom.Graph)
    $after = Get-SettledZoomFrame $Zoom
    $direction = if ($Out) { 'out' } else { 'in' }
    Assert-True ([TestDesktop]::Difference($Before, $during) -gt 0.01) "Zooming $direction leaves the old graph"
    Assert-True ([TestDesktop]::Difference($after, $during) -gt 0.01) "Zooming $direction shows intermediate frames"
    return $after
}

function Assert-ZoomIsImmediate {
    param($Zoom, [string] $Because, [switch] $Out)
    if ($Out) { Invoke-ZoomOut $Zoom; Wait-ZoomState $Zoom $false 'Zooming out clears zoom state' }
    else { Invoke-ZoomIn $Zoom; Wait-ZoomState $Zoom $true 'Zooming in activates zoom state' }
    Start-Sleep -Milliseconds 250
    $frame = [TestDesktop]::Capture($Zoom.Graph)
    $settled = Get-SettledZoomFrame $Zoom
    Assert-FrameEqual $frame $settled $Because 'immediate'
    return $settled
}

function Test-ZoomMenuState {
    param($Context, $Case)
    foreach ($value in 0, 1, 2, 3) {
        $app = Start-TestApp @($Context.Fixture) -Settings @{ Options = @{ GraphViewZoomAnimation = $value } }
        Get-AppList $app -AllFiles | Out-Null
        Assert-Equal (Get-AppCommandState $app 'ID_VIEW_ZOOM_ANIMATION').Checked ($value -ne 0) `
            "Zoom Animation menu check reflects stored mode $value"
        Stop-TestApp $app
    }
    $app = Start-TestApp @($Context.Fixture) -Settings @{ Options = @{ GraphViewZoomAnimation = 3 } }
    $runner = $app.Runner
    Get-AppList $app -AllFiles | Out-Null
    Invoke-AppCommand $app 'ID_VIEW_ZOOM_ANIMATION'
    Assert-True (-not (Get-AppCommandState $app 'ID_VIEW_ZOOM_ANIMATION').Checked) `
        'Toggling from a fixed mode turns animation off'
    Stop-TestApp $app
    $app = Start-TestApp @($Context.Fixture) -Runner $runner
    Get-AppList $app -AllFiles | Out-Null
    Assert-True (-not (Get-AppCommandState $app 'ID_VIEW_ZOOM_ANIMATION').Checked) 'Disabled animation persists across restarts'
    Invoke-AppCommand $app 'ID_VIEW_ZOOM_ANIMATION'
    Assert-True (Get-AppCommandState $app 'ID_VIEW_ZOOM_ANIMATION').Checked 'Toggling from off turns animation on'
    Stop-TestApp $app
    $app = Start-TestApp @($Context.Fixture) -Runner $runner
    Get-AppList $app -AllFiles | Out-Null
    Assert-True (Get-AppCommandState $app 'ID_VIEW_ZOOM_ANIMATION').Checked 'Enabled animation persists across restarts'
}

function Test-ZoomCycle {
    param($Context, $Case)
    if ($Case.Folder -eq 'shallow') {
        # Only the unzoomed flame graph is tall enough to need a scroll bar.
        New-TestFile (Join-Path $Context.Fixture ('deep' + '\d' * 60 + '\file.bin')) 65537 1 | Out-Null
        foreach ($index in 1..6) {
            New-TestFile (Join-Path $Context.Fixture "shallow\file-$index.f$index") (8192 * $index) $index | Out-Null
        }
    } else { New-TestTree | Out-Null }

    $zoom = Start-ZoomApp $Context.Fixture $Case.Mode $Case.Length $Case.Command $Case.Folder
    if ($Case.WindowsOff) { [void] [TestDesktop]::ClientAreaAnimation($false) }
    $baseline = Assert-GraphRendered $zoom.App
    if ($Case.Immediate) {
        $zoomed = Assert-ZoomIsImmediate $zoom 'Disabled animation zooms straight to the final frame'
    } else {
        $zoomed = Assert-ZoomAnimates $zoom $baseline
    }
    if ($Case.Folder -eq 'shallow') {
        Assert-True ($zoomed.Width -gt $baseline.Width) 'Zooming in removes the scroll bar'
    }
    Assert-True ([TestDesktop]::Difference($baseline, $zoomed) -gt 0.01) 'The settled zoomed frame differs from the unzoomed frame'
    Assert-True ([TestDesktop]::ColorCount($zoomed) -gt 24) 'The settled zoomed frame contains painted data'
    if ($Case.Immediate) {
        $restored = Assert-ZoomIsImmediate $zoom 'Disabled animation zooms out straight to the final frame' -Out
    } else {
        $restored = Assert-ZoomAnimates $zoom $zoomed -Out
    }
    Assert-FrameEqual $baseline $restored 'Zoom in and out leaves no stale transition pixels' 'zoom-cycle'
}

function Test-ZoomClick {
    param($Context, $Case)
    New-TestTree | Out-Null
    $zoom = Start-ZoomApp $Context.Fixture $Case.Mode 2000
    Invoke-ZoomIn $zoom
    Wait-ZoomState $zoom $true 'Zooming in activates zoom state'
    [TestDesktop]::CtrlClickCenter($zoom.Graph)
    Get-SettledZoomFrame $zoom | Out-Null
    Assert-Equal (Find-AppRow $zoom.Tree 'selected-a.bin' -Optional) -1 'A click during the transition selects nothing'
    [TestDesktop]::Activate($zoom.App.Window)
    [TestDesktop]::CtrlClickCenter($zoom.Graph)
    Wait-Until { (Find-AppRow $zoom.Tree 'selected-a.bin' -Optional) -ge 0 } 'The same click works afterward' | Out-Null
}

function Test-ZoomInterruption {
    param($Context, $Case)
    New-TestTree | Out-Null
    $zoom = Start-ZoomApp $Context.Fixture $Case.Mode 2000
    $baseline = Assert-GraphRendered $zoom.App
    Invoke-ZoomIn $zoom
    switch ($Case.Action) {
        'zoomout' {
            Wait-ZoomState $zoom $true 'Zoom state is entered before interrupting'
            Invoke-ZoomOut $zoom
        }
        'hide' {
            foreach ($visible in $false, $true) {
                Invoke-AppCommand $zoom.App 'ID_VIEW_SHOWVISUALIZATION'
                Wait-Until { ([TestDesktop]::ClientSize($zoom.Graph) -gt 40).Count -eq 2 -eq $visible } `
                    'The graph pane follows the visualization toggle' | Out-Null
            }
        }
        'resize' {
            $rect = [TestDesktop]::Rectangle($zoom.App.Window)
            [TestDesktop]::Position($zoom.App.Window, $rect[0], $rect[1], 900, 640)
            [TestDesktop]::Position($zoom.App.Window, $rect[0], $rect[1], $rect[2] - $rect[0], $rect[3] - $rect[1])
        }
    }
    [TestDesktop]::ParkCursor($zoom.App.Window)
    Assert-True (-not $zoom.App.Process.HasExited) 'Interrupting a running transition keeps the application alive'
    Get-SettledZoomFrame $zoom | Out-Null
    if ((Get-AppCommandState $zoom.App 'ID_TREEMAP_ZOOMOUT').Enabled) { Invoke-ZoomOut $zoom }
    Wait-ZoomState $zoom $false 'The view returns to the unzoomed root'
    Assert-FrameEqual $baseline (Get-SettledZoomFrame $zoom) `
        'An interrupted transition settles to the normal unzoomed render' 'zoom-interrupt'
}

function Test-ZoomResources {
    param($Context, $Case)
    New-TestTree | Out-Null
    $zoom = Start-ZoomApp $Context.Fixture $Case.Mode 120
    foreach ($cycle in 0..12) {
        Invoke-ZoomIn $zoom; Wait-ZoomState $zoom $true 'Cycle zoom in'; Get-SettledZoomFrame $zoom | Out-Null
        Invoke-ZoomOut $zoom; Wait-ZoomState $zoom $false 'Cycle zoom out'; Get-SettledZoomFrame $zoom | Out-Null
        if ($cycle -eq 0) { $baseline = [TestDesktop]::GdiObjects($zoom.App.Process.Handle) }
    }
    $after = [TestDesktop]::GdiObjects($zoom.App.Process.Handle)
    Assert-True ($after -le $baseline + 16) `
        "Repeated zoom transitions keep GDI resources bounded (before=$baseline, after=$after)"
}

Register-Scenario zoomanim.menu-state Rendering 'Zoom Animation menu state and toggle persist and follow the stored mode' `
    Test-ZoomMenuState -Tags Desktop,Persistence -Requires Windows,Desktop
foreach ($view in $script:ZoomViews) {
    foreach ($mode in @{ Id = 'morph'; Value = 2 }, @{ Id = 'wireframe'; Value = 3 }) {
        $immediate = $mode.Id -eq 'wireframe' -and $view.Id -eq 'sunburst'
        Register-Scenario "zoomanim.cycle.$($mode.Id).$($view.Id)" Rendering `
            'Animated zoom in and out settle to the same frames as the static render' `
            Test-ZoomCycle -Tags Desktop,Rendering -Requires Windows,Desktop `
            -Data @{ Mode = $mode.Value; Length = 1000; Command = $view.Command; Folder = $view.Folder; Immediate = $immediate; WindowsOff = $false }
    }
}
foreach ($off in @(
    @{ Id = 'mode'; Mode = 0; Length = 1000; WindowsOff = $false }
    @{ Id = 'length'; Mode = 2; Length = 0; WindowsOff = $false }
    @{ Id = 'windows'; Mode = 1; Length = 1000; WindowsOff = $true }
)) {
    Register-Scenario "zoomanim.off.$($off.Id)" Rendering 'Disabled animation zooms straight to the final frames' `
        Test-ZoomCycle -Tags Desktop,Rendering -Requires Windows,Desktop `
        -Data @{ Mode = $off.Mode; Length = $off.Length; Command = 'ID_VIEW_TREEMAP_ROWS'; Folder = 'alpha'; Immediate = $true; WindowsOff = $off.WindowsOff }
}
foreach ($mode in @{ Id = 'morph'; Value = 2 }, @{ Id = 'wireframe'; Value = 3 }) {
    Register-Scenario "zoomanim.click.$($mode.Id)" Rendering 'Clicks during a zoom transition do not reach items that are not shown' `
        Test-ZoomClick -Tags Desktop,Race -Requires Windows,Desktop -Data @{ Mode = $mode.Value }
    foreach ($action in 'zoomout', 'hide', 'resize') {
        Register-Scenario "zoomanim.interrupt.$($mode.Id).$action" Rendering `
            'Interrupting a running zoom transition recovers to a clean render' `
            Test-ZoomInterruption -Tags Desktop,Rendering,Race -Requires Windows,Desktop `
            -Data @{ Mode = $mode.Value; Action = $action }
    }
    Register-Scenario "zoomanim.resources.$($mode.Id)" Rendering 'Repeated zoom transitions release obsolete GDI resources' `
        Test-ZoomResources -Tags Desktop,Rendering,Extended -Requires Windows,Desktop -Data @{ Mode = $mode.Value }
}