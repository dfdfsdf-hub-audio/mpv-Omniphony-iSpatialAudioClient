$ErrorActionPreference = "Stop"
$PSNativeCommandUseErrorActionPreference = $true
Set-StrictMode -Version Latest

$subprojects = "subprojects"

if (-not (Test-Path $subprojects)) {
    New-Item -Path $subprojects -ItemType Directory | Out-Null
}

# ============================================================
# 1. Shaderc wrapper
# ============================================================

if (-not (Test-Path "$subprojects/shaderc_cmake")) {
    git clone https://github.com/google/shaderc --depth 1 $subprojects/shaderc_cmake

    if ($LASTEXITCODE -ne 0) {
        throw "Failed to clone shaderc."
    }

    $shadercCMake = "$subprojects/shaderc_cmake/third_party/CMakeLists.txt"

    if (!(Test-Path $shadercCMake)) {
        throw "shaderc third_party/CMakeLists.txt not found."
    }

    $cmakeContent = Get-Content $shadercCMake -Raw

    $oldCode = 'set(GLSLANG_ENABLE_INSTALL $<NOT:${SKIP_GLSLANG_INSTALL}>)'

    $newCode = @'
if (SKIP_GLSLANG_INSTALL)
  set(GLSLANG_ENABLE_INSTALL OFF)
else()
  set(GLSLANG_ENABLE_INSTALL ON)
endif()
'@

    if ($cmakeContent.Contains($oldCode)) {
        $cmakeContent = $cmakeContent.Replace($oldCode, $newCode)
        Set-Content -Path $shadercCMake -Value $cmakeContent -NoNewline
        Write-Host "Successfully patched shaderc CMakeLists.txt."
    }
    elseif ($cmakeContent.Contains('if (SKIP_GLSLANG_INSTALL)')) {
        Write-Host "shaderc patch already applied."
    }
    else {
        throw "Unable to locate GLSLANG_ENABLE_INSTALL expression in shaderc."
    }
}

if (-not (Test-Path "$subprojects/shaderc")) {
    New-Item -Path "$subprojects/shaderc" -ItemType Directory | Out-Null
}

Set-Content -Path "$subprojects/shaderc/meson.build" -Value @"
project('shaderc', 'cpp', version: '2024.1')

python = find_program('python3')
run_command(python, '../shaderc_cmake/utils/git-sync-deps', check: true)

cmake = import('cmake')
opts = cmake.subproject_options()
opts.add_cmake_defines({
    'CMAKE_MSVC_RUNTIME_LIBRARY': 'MultiThreadedDLL',
    'CMAKE_POLICY_DEFAULT_CMP0091': 'NEW',
    'SHADERC_SKIP_INSTALL': 'ON',
    'SHADERC_SKIP_TESTS': 'ON',
    'SHADERC_SKIP_EXAMPLES': 'ON',
    'SHADERC_SKIP_COPYRIGHT_CHECK': 'ON',
    # shaderc defaults this to OFF and overrides CMAKE_MSVC_RUNTIME_LIBRARY with static CRT.
    'SHADERC_ENABLE_SHARED_CRT': 'ON'
})
shaderc_proj = cmake.subproject('shaderc_cmake', options: opts)
shaderc_dep = declare_dependency(dependencies: [
    shaderc_proj.dependency('shaderc'),
    shaderc_proj.dependency('shaderc_util'),
    shaderc_proj.dependency('SPIRV-Tools-static'),
    shaderc_proj.dependency('SPIRV-Tools-opt'),
    shaderc_proj.dependency('glslang'),
])
meson.override_dependency('shaderc', shaderc_dep)
"@

# ============================================================
# 2. SPIRV-Cross wrapper
# ============================================================

if (-not (Test-Path "$subprojects/spirv-cross-c-shared")) {
    New-Item -Path "$subprojects/spirv-cross-c-shared" -ItemType Directory | Out-Null
}

Set-Content -Path "$subprojects/spirv-cross-c-shared/meson.build" -Value @"
project('spirv-cross', 'cpp', version: '0.59.0')
cmake = import('cmake')
opts = cmake.subproject_options()
opts.add_cmake_defines({
    'CMAKE_MSVC_RUNTIME_LIBRARY': 'MultiThreadedDLL',
    'CMAKE_POLICY_DEFAULT_CMP0091': 'NEW',
    'SPIRV_CROSS_EXCEPTIONS_TO_ASSERTIONS': 'ON',
    'SPIRV_CROSS_CLI': 'OFF',
    'SPIRV_CROSS_ENABLE_TESTS': 'OFF',
    'SPIRV_CROSS_ENABLE_MSL': 'OFF',
    'SPIRV_CROSS_ENABLE_CPP': 'OFF',
    'SPIRV_CROSS_ENABLE_REFLECT': 'OFF',
    'SPIRV_CROSS_ENABLE_UTIL': 'OFF',
})
spirv_cross_proj = cmake.subproject('spirv-cross', options: opts)
spirv_cross_c_dep = declare_dependency(dependencies: [
    spirv_cross_proj.dependency('spirv-cross-c'),
    spirv_cross_proj.dependency('spirv-cross-core'),
    spirv_cross_proj.dependency('spirv-cross-glsl'),
    spirv_cross_proj.dependency('spirv-cross-hlsl'),
])
meson.override_dependency('spirv-cross-c-shared', spirv_cross_c_dep)
"@

# ============================================================
# 3. Vulkan Loader wrapper
# ============================================================

if (-not (Test-Path "$subprojects/vulkan")) {
    New-Item -Path "$subprojects/vulkan" -ItemType Directory | Out-Null
}

Set-Content -Path "$subprojects/vulkan/meson.build" -Value @"
project('vulkan', 'cpp', version: '1.3.285')
cmake = import('cmake')
opts = cmake.subproject_options()
opts.add_cmake_defines({
    'CMAKE_MSVC_RUNTIME_LIBRARY': 'MultiThreadedDLL',
    'CMAKE_POLICY_DEFAULT_CMP0091': 'NEW',
    'UPDATE_DEPS': 'ON',
    'USE_GAS': 'ON',
})
opts.append_link_args(['/DEF:../subprojects/vulkan-loader/loader/vulkan-1.def'], target: 'vulkan')
vulkan_proj = cmake.subproject('vulkan-loader', options: opts)
vulkan_dep = vulkan_proj.dependency('vulkan')
meson.override_dependency('vulkan', vulkan_dep)
"@

# ============================================================
# 4. libjxl wrapper
# ============================================================

if (-not (Test-Path "$subprojects/libjxl")) {
    New-Item -Path "$subprojects/libjxl" -ItemType Directory | Out-Null
}

Set-Content -Path "$subprojects/libjxl/meson.build" -Value @"
project('libjxl', 'cpp', version: '0.12.0')
cmake = import('cmake')
opts = cmake.subproject_options()
opts.add_cmake_defines({
    'CMAKE_MSVC_RUNTIME_LIBRARY': 'MultiThreadedDLL',
    'CMAKE_POLICY_DEFAULT_CMP0091': 'NEW',
    'BUILD_SHARED_LIBS': 'OFF',
    'BUILD_TESTING': 'OFF',
})
libjxl_proj = cmake.subproject('libjxl-cmake', options: opts)
libjxl_dep = declare_dependency(dependencies: [
    libjxl_proj.dependency('jxl'),
    libjxl_proj.dependency('jxl_base'),
    libjxl_proj.dependency('jxl_cms'),
    libjxl_proj.dependency('hwy'),
    libjxl_proj.dependency('brotlicommon'),
    libjxl_proj.dependency('brotlidec'),
    libjxl_proj.dependency('brotlienc'),
])
meson.override_dependency('libjxl', libjxl_dep)
libjxl_threads_dep = libjxl_proj.dependency('jxl_threads')
meson.override_dependency('libjxl_threads', libjxl_threads_dep)
"@

# ============================================================
# 5. AOM wrapper
# ============================================================

if (-not (Test-Path "$subprojects/aom")) {
    New-Item -Path "$subprojects/aom" -ItemType Directory | Out-Null
}

Set-Content -Path "$subprojects/aom/meson.build" -Value @"
project('aom', 'cpp', version: '3.13.1')
cmake = import('cmake')
opts = cmake.subproject_options()
opts.add_cmake_defines({
    'CMAKE_MSVC_RUNTIME_LIBRARY': 'MultiThreadedDLL',
    'CMAKE_POLICY_DEFAULT_CMP0091': 'NEW',
    'BUILD_SHARED_LIBS': 'OFF',
    'BUILD_TESTING': 'OFF',
})
aom_proj = cmake.subproject('aom-cmake', options: opts)
aom_dep = aom_proj.dependency('aom')
meson.override_dependency('aom', aom_dep)
"@

# ============================================================
# 6. Dependency Wrap configurations
# ============================================================

$projects = @(
    @{
        Path = "$subprojects/ffmpeg.wrap"
        URL = "https://gitlab.freedesktop.org/gstreamer/meson-ports/ffmpeg.git"
        Revision = "meson-8.0"
        Provides = @(
            "dependency_names = libavcodec, libavdevice, libavfilter, libavformat, libavutil, libswresample, libswscale"
            "program_names = ffmpeg"
        )
    },
    @{
        Path = "$subprojects/libass.wrap"
        URL = "https://github.com/libass/libass"
        Revision = "master"
    },
    @{
        Path = "$subprojects/libplacebo.wrap"
        URL = "https://code.videolan.org/videolan/libplacebo.git"
        Revision = "master"
    },
    @{
        Path = "$subprojects/dav1d.wrap"
        URL = "https://code.videolan.org/videolan/dav1d"
        Revision = "master"
        Provides = @(
            "dav1d = dav1d_dep"
        )
    },
    @{
        Path = "$subprojects/spirv-cross.wrap"
        URL = "https://github.com/KhronosGroup/SPIRV-Cross"
        Revision = "main"
        Method = "cmake"
    },
    @{
        Path = "$subprojects/vulkan-loader.wrap"
        URL = "https://github.com/KhronosGroup/Vulkan-Loader"
        Revision = "main"
        Method = "cmake"
    },
    @{
        Path = "$subprojects/libjxl-cmake.wrap"
        URL = "https://github.com/libjxl/libjxl"
        Revision = "main"
    },
    @{
        Path = "$subprojects/aom-cmake.wrap"
        URL = "https://aomedia.googlesource.com/aom"
        Revision = "main"
    }
)

foreach ($project in $projects) {
    $content = @"
[wrap-git]
url = $($project.URL)
revision = $($project.Revision)
depth = 1
clone-recursive = true
"@

    if ($project.ContainsKey('Method')) {
        $content += "`nmethod = $($project.Method)"
    }

    if ($project.ContainsKey('Provides')) {
        $provide = "[provide]`n$($project.Provides -join "`n")"
        $content += "`n$provide"
    }

    Set-Content -Path $project.Path -Value $content
}

# ============================================================
# 6.0 FFmpeg Vulkan-Headers 1.4.370+ compatibility
# ============================================================

# Vulkan-Headers 1.4.370 removed the registry-generated macro for
# VK_KHR_portability_subset because the extension was marked permanently
# disabled. FFmpeg 8.0 still references that macro. Keep the extension name
# as a literal string, matching the upstream FFmpeg compatibility fix.
meson subprojects download ffmpeg

if ($LASTEXITCODE -ne 0) {
    throw "Failed to download FFmpeg."
}

$ffmpegVulkanSource = "$subprojects/ffmpeg/libavutil/hwcontext_vulkan.c"

if (!(Test-Path $ffmpegVulkanSource)) {
    throw "FFmpeg Vulkan hardware context source not found: $ffmpegVulkanSource"
}

$ffmpegVulkanContent = Get-Content $ffmpegVulkanSource -Raw
$oldPortabilityName = "VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME"
$newPortabilityName = '"VK_KHR_portability_subset"'

if ($ffmpegVulkanContent.Contains($oldPortabilityName)) {
    $ffmpegVulkanContent = $ffmpegVulkanContent.Replace($oldPortabilityName, $newPortabilityName)
    Set-Content -Path $ffmpegVulkanSource -Value $ffmpegVulkanContent -NoNewline
    Write-Host "Patched FFmpeg Vulkan portability-subset extension name."
}
elseif ($ffmpegVulkanContent.Contains($newPortabilityName)) {
    Write-Host "FFmpeg Vulkan portability-subset compatibility patch already applied."
}
else {
    throw "Unable to locate FFmpeg VK_KHR_portability_subset reference. Upstream source may have changed."
}

# ============================================================
# 6.1 libplacebo MSVC C11 atomics compatibility
# ============================================================

# Fetch libplacebo before Meson setup so its atomic feature test can be
# patched deterministically. The upstream probe uses "_Atomic uint32_t",
# which is not accepted by MSVC's stdatomic.h compatibility macros.
meson subprojects download libplacebo

if ($LASTEXITCODE -ne 0) {
    throw "Failed to download libplacebo."
}

# ============================================================
# 6.1 libplacebo MSVC compiler-flag compatibility
# ============================================================

# libplacebo currently adds GCC/Clang-only warning and optimization flags
# unconditionally. MSVC cl.exe interprets these as invalid options (for
# example, /Wundef triggers D8021). Keep the shared preprocessor defines,
# but add GCC/Clang warning flags only for non-MSVC compiler syntax.
$libplaceboRootMeson = "$subprojects/libplacebo/meson.build"

if (!(Test-Path $libplaceboRootMeson)) {
    throw "libplacebo meson.build not found: $libplaceboRootMeson"
}

$libplaceboRootContent = Get-Content $libplaceboRootMeson -Raw

$oldCompilerFlags = @'
### Global build options
build_opts = [
  # Warnings
  '-Wundef', '-Wshadow', '-Wparentheses', '-Wpointer-arith',
  '-fno-math-errno', '-fno-signed-zeros', '-fno-trapping-math',
]

link_args = []

cc = meson.get_compiler('c')
cxx = meson.get_compiler('cpp')

c_opts = [
  '-D_ISOC99_SOURCE', '-D_ISOC11_SOURCE', '-D_GNU_SOURCE', '-U__STRICT_ANSI__',
  '-Wmissing-prototypes',

  # Warnings to ignore
  '-Wno-sign-compare', '-Wno-unused-parameter',
  '-Wno-missing-field-initializers', '-Wno-type-limits',

  # Warnings to treat as errors
  '-Werror=implicit-function-declaration',
]
'@

$newCompilerFlags = @'
### Global build options
cc = meson.get_compiler('c')
cxx = meson.get_compiler('cpp')

build_opts = []
c_opts = [
  '-D_ISOC99_SOURCE', '-D_ISOC11_SOURCE', '-D_GNU_SOURCE', '-U__STRICT_ANSI__',
]

if cc.get_argument_syntax() != 'msvc'
  build_opts += [
    '-Wundef', '-Wshadow', '-Wparentheses', '-Wpointer-arith',
    '-fno-math-errno', '-fno-signed-zeros', '-fno-trapping-math',
  ]
  c_opts += [
    '-Wmissing-prototypes',
    '-Wno-sign-compare', '-Wno-unused-parameter',
    '-Wno-missing-field-initializers', '-Wno-type-limits',
    '-Werror=implicit-function-declaration',
  ]
endif

link_args = []
'@

if ($libplaceboRootContent.Contains($newCompilerFlags)) {
    Write-Host "libplacebo MSVC compiler-flag compatibility patch already applied."
}
elseif ($libplaceboRootContent.Contains($oldCompilerFlags)) {
    $libplaceboRootContent = $libplaceboRootContent.Replace($oldCompilerFlags, $newCompilerFlags)
    Set-Content -Path $libplaceboRootMeson -Value $libplaceboRootContent -NoNewline
    Write-Host "Patched libplacebo GCC/Clang-only flags for MSVC."
}
else {
    throw "Unable to locate libplacebo global compiler flags. Upstream source may have changed."
}

$libplaceboMeson = "$subprojects/libplacebo/src/meson.build"

if (!(Test-Path $libplaceboMeson)) {
    throw "libplacebo src/meson.build not found: $libplaceboMeson"
}

$libplaceboContent = Get-Content $libplaceboMeson -Raw

$oldAtomicBlock = @'
# Work around missing atomics on some (obscure) platforms
atomic_test = '''
#include <stdatomic.h>
#include <stdint.h>
int main(void) {
  _Atomic uint32_t x32;
  atomic_init(&x32, 0);
}'''

if not cc.links(atomic_test)
  build_deps += cc.find_library('atomic')
endif
'@

$newAtomicBlock = @'
# Work around missing atomics on some (obscure) platforms.
# MSVC exposes C11 atomics through its stdatomic.h compatibility layer.
# Use the standard _Atomic(type) spelling, and enable that implementation.
atomic_test = '''
#include <stdatomic.h>
#include <stdint.h>
int main(void) {
  _Atomic(uint32_t) x32;
  atomic_init(&x32, 0);
}'''

atomic_args = []
if cc.get_id() == 'msvc'
  atomic_args += ['/experimental:c11atomics']
  add_project_arguments(atomic_args, language: 'c')
endif

if not cc.links(atomic_test, args: atomic_args)
  if cc.get_id() == 'msvc'
    error('MSVC C11 atomics are unavailable. Update the Visual Studio C++ toolchain.')
  endif
  build_deps += cc.find_library('atomic')
endif
'@

if ($libplaceboContent.Contains($newAtomicBlock)) {
    Write-Host "libplacebo MSVC C11 atomics patch already applied."
}
elseif ($libplaceboContent.Contains($oldAtomicBlock)) {
    $libplaceboContent = $libplaceboContent.Replace($oldAtomicBlock, $newAtomicBlock)
    Set-Content -Path $libplaceboMeson -Value $libplaceboContent -NoNewline
    Write-Host "Applied libplacebo MSVC C11 atomics compatibility patch."
}
else {
    throw "Unable to locate the expected libplacebo atomic test. Upstream source may have changed."
}

# ============================================================
# 6.2 Vulkan Loader CMake/MSVC linker argument compatibility
# ============================================================

# Meson's CMake subproject backend currently forwards CMake's LINKER:
# wrapper literally to link.exe in this build. MSVC link.exe does not
# understand that wrapper; pass the native linker switches instead.
meson subprojects download vulkan-loader

if ($LASTEXITCODE -ne 0) {
    throw "Failed to download Vulkan-Loader."
}

$vulkanCMake = "$subprojects/vulkan-loader/CMakeLists.txt"

if (!(Test-Path $vulkanCMake)) {
    throw "Vulkan-Loader CMakeLists.txt not found: $vulkanCMake"
}

$vulkanContent = Get-Content $vulkanCMake -Raw

# Keep Control Flow Guard enabled, but do not export EHCONT as an
# INTERFACE link option: Meson's CMake dependency bridge propagates that
# option to mpv.exe, whose third-party static objects were not built with
# /guard:ehcont. Apply EHCONT privately to the Vulkan Loader DLL instead.
$vulkanPatched = $vulkanContent.Replace('"LINKER:/guard:cf"', '"/guard:cf"')
$ehcontInterfaceOption = 'target_link_options(loader_common_options INTERFACE "LINKER:/guard:ehcont")'
if ($vulkanPatched.Contains($ehcontInterfaceOption)) {
    $vulkanPatched = $vulkanPatched.Replace(
        $ehcontInterfaceOption,
        '# EHCONT is applied privately to the Vulkan Loader DLL in loader/CMakeLists.txt.'
    )
}
elseif (-not $vulkanPatched.Contains('EHCONT is applied privately to the Vulkan Loader DLL')) {
    throw "Unable to locate Vulkan-Loader EHCONT INTERFACE link option."
}

if ($vulkanPatched.Contains('"LINKER:/guard:cf"')) {
    throw "Failed to normalize Vulkan-Loader Control Flow Guard linker option."
}

Set-Content -Path $vulkanCMake -Value $vulkanPatched -NoNewline

$loaderCMake = "$subprojects/vulkan-loader/loader/CMakeLists.txt"
if (!(Test-Path $loaderCMake)) {
    throw "Vulkan-Loader loader/CMakeLists.txt not found: $loaderCMake"
}

$loaderContent = Get-Content $loaderCMake -Raw
$privateEhcontOption = 'target_link_options(vulkan PRIVATE "/guard:ehcont")'
if (-not $loaderContent.Contains($privateEhcontOption)) {
    $loaderAnchor = 'target_link_libraries(vulkan PRIVATE loader_specific_options)'
    $loaderAnchorIndex = $loaderContent.IndexOf($loaderAnchor)
    if ($loaderAnchorIndex -lt 0) {
        throw "Unable to locate Vulkan Loader target link configuration."
    }
    $insertAt = $loaderAnchorIndex + $loaderAnchor.Length
    $loaderContent = $loaderContent.Insert(
        $insertAt,
        [Environment]::NewLine + '    ' + $privateEhcontOption
    )
    Set-Content -Path $loaderCMake -Value $loaderContent -NoNewline
    Write-Host "Scoped EHCONT linker metadata to the Vulkan Loader DLL."
}
else {
    Write-Host "Vulkan Loader private EHCONT linker option already applied."
}

# ============================================================
# 7. Meson configuration
# ============================================================

Write-Host "`n[1/5] Configuring mpv with Meson..." -ForegroundColor Cyan

meson setup build-spatial `
    --wrap-mode=forcefallback `
    -Ddefault_library=static `
    -Dlibmpv=true `
    -Dtests=true `
    -Dgpl=true `
    -Dwasapi=enabled `
    -Dorender=enabled `
    -Dffmpeg:gpl=enabled `
    -Dffmpeg:tests=enabled `
    -Dffmpeg:programs=enabled `
    -Dffmpeg:sdl2=disabled `
    -Dffmpeg:vulkan=auto `
    -Dffmpeg:libdav1d=enabled `
    -Dffmpeg:libjxl=enabled `
    -Dffmpeg:libaom=enabled `
    -Dlcms2:fastfloat=true `
    -Dlcms2:jpeg=disabled `
    -Dlcms2:tiff=disabled `
    -Dlibass:test=enabled `
    -Dlibjpeg-turbo:tests=disabled `
    -Dlibusb:tests=false `
    -Dlibusb:examples=false `
    -Dlibplacebo:demos=false `
    -Dlibplacebo:lcms=enabled `
    -Dlibplacebo:shaderc=enabled `
    -Dlibplacebo:tests=false `
    -Dlibplacebo:vulkan=enabled `
    -Dlibplacebo:d3d11=enabled `
    -Dxxhash:inline-all=true `
    -Dxxhash:cli=false `
    -Dluajit:amalgam=true `
    -Dd3d11=enabled `
    -Dvulkan=enabled `
    -Djavascript=enabled `
    -Dwin32-smtc=enabled `
    -Dlua=luajit `
    -Ddrm=disabled `
    -Dlibarchive=disabled `
    -Drubberband=disabled `
    -Dwayland=disabled `
    -Dx11=disabled

if ($LASTEXITCODE -ne 0) {
    throw "Meson configuration failed!"
}

Write-Host "[OK] Meson configuration completed." -ForegroundColor Green

# ============================================================
# 8. Complete Ninja build
# ============================================================

Write-Host "`n[2/5] Building mpv.exe, mpv.com and libmpv.a..." -ForegroundColor Cyan

ninja -C build-spatial mpv.exe mpv.com libmpv.a

if ($LASTEXITCODE -ne 0) {
    throw "Ninja build failed!"
}

Write-Host "[OK] Ninja build completed." -ForegroundColor Green

# ============================================================
# 9. Vulkan DLL deployment
# ============================================================

Write-Host "`n[3/5] Deploying Vulkan Loader..." -ForegroundColor Cyan

$VulkanDll = "./build-spatial/subprojects/vulkan-loader/vulkan.dll"
$VulkanDestination = "./build-spatial/vulkan-1.dll"

if (Test-Path $VulkanDll) {
    Copy-Item $VulkanDll $VulkanDestination -Force
    Write-Host "[OK] Vulkan DLL deployed." -ForegroundColor Green
}
elseif (Test-Path $VulkanDestination) {
    Write-Host "[OK] Existing Vulkan DLL found." -ForegroundColor Green
}
else {
    Write-Warning "Vulkan DLL not found. Check Vulkan Loader output and runtime dependencies."
}

# ============================================================
# 10. Copy Windows batch files
# ============================================================

Write-Host "`n[4/5] Copying Windows batch files..." -ForegroundColor Cyan

$BatchFiles = Get-ChildItem "./etc" -Filter "mpv-*.bat" -File

if ($BatchFiles.Count -gt 0) {
    Copy-Item $BatchFiles.FullName "./build-spatial/" -Force
    Write-Host "[OK] Windows batch files copied." -ForegroundColor Green
}
else {
    Write-Warning "No mpv batch files found."
}

# ============================================================
# 11. Verify build artifacts
# ============================================================

Write-Host "`nChecking build artifacts..." -ForegroundColor Cyan

$Targets = @(
    "mpv.exe",
    "mpv.com",
    "libmpv.a"
)

foreach ($Target in $Targets) {
    $Path = Join-Path "./build-spatial" $Target

    if (!(Test-Path $Path)) {
        throw "Missing build artifact: $Target"
    }

    Write-Host "[OK] $Target" -ForegroundColor Green
}

# ============================================================
# 12. Runtime test
# ============================================================

Write-Host "`n[5/5] Running mpv runtime test..." -ForegroundColor Cyan

& "./build-spatial/mpv.com" -v --no-config

if ($LASTEXITCODE -ne 0) {
    throw "mpv runtime test failed! Exit code: $LASTEXITCODE"
}

# ============================================================
# 13. Build summary
# ============================================================

Write-Host ""
Write-Host "============================================" -ForegroundColor Green
Write-Host " MPV BUILD SUCCESSFUL" -ForegroundColor Green
Write-Host "============================================" -ForegroundColor Green

Write-Host "[OK] Meson configuration"
Write-Host "[OK] Ninja compilation"
Write-Host "[OK] mpv.exe"
Write-Host "[OK] mpv.com"
Write-Host "[OK] libmpv.a"
Write-Host "[OK] Runtime startup test"

Write-Host ""
Write-Host "Build directory: ./build-spatial" -ForegroundColor Cyan
Write-Host "============================================"
