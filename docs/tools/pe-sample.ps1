# PE32+ 最小可执行样例：ml64 汇编 + link 出 0-CRT 控制台程序
# 用法：powershell -ExecutionPolicy Bypass -File pe-sample.ps1 [-OutDir <目录>]
# 结论落标准输出；失败退出码 1
# 依赖：VS 的 ml64.exe / link.exe 在 PATH（vcvars64.bat 环境）

param(
    [string]$OutDir = "$env:TEMP\pe-sample"
)

$ErrorActionPreference = "Stop"
# SSH 管道按 UTF-8 取输出

$asm = @'
; PE32+ 最小控制台样例：只依赖 kernel32
EXTERN GetStdHandle:PROC
EXTERN WriteFile:PROC
EXTERN ExitProcess:PROC

STD_OUTPUT_HANDLE EQU -11

.data
msg     db "hello from PE32+", 10
msglen  equ $ - msg
written dq 0

.code
start PROC
    sub  rsp, 48
    mov  ecx, STD_OUTPUT_HANDLE
    call GetStdHandle
    mov  rcx, rax
    lea  rdx, msg
    mov  r8d, msglen
    lea  r9, written
    mov  qword ptr [rsp+32], 0
    call WriteFile
    xor  ecx, ecx
    call ExitProcess
start ENDP
END
'@

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$asmPath = Join-Path $OutDir "hello.asm"
$objPath = Join-Path $OutDir "hello.obj"
$exePath = Join-Path $OutDir "hello.exe"
$asm | Set-Content -Path $asmPath -Encoding ASCII

Push-Location $OutDir
try {
    & ml64.exe /c /nologo /Fo"$objPath" "$asmPath"
    if ($LASTEXITCODE -ne 0) { throw "ml64 失败" }
    & link.exe /nologo /SUBSYSTEM:CONSOLE /ENTRY:start /NODEFAULTLIB /OUT:"$exePath" "$objPath" kernel32.lib
    if ($LASTEXITCODE -ne 0) { throw "link 失败" }
} finally {
    Pop-Location
}

$out = & $exePath
$rc = $LASTEXITCODE
if ($rc -ne 0) { throw "运行退出码 $rc" }
if ($out -ne "hello from PE32+") { throw "输出不符：$out" }

$dump = & dumpbin.exe /headers "$exePath" 2>$null | Select-String "machine \(|subsystem"
$imports = & dumpbin.exe /imports "$exePath" 2>$null | Select-String "\bKERNEL32.dll|\bWriteFile|\bGetStdHandle|\bExitProcess"

Write-Output ("PE sample: exe " + $exePath)
foreach ($line in $dump) { Write-Output ("PE sample: header " + $line.Line.Trim()) }
foreach ($line in $imports) { Write-Output ("PE sample: import " + $line.Line.Trim()) }
Write-Output "PE sample: ok"
exit 0
