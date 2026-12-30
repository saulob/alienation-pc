#!/usr/bin/env bash
# Packages the tested Linux build as dist/AlienationPC-v<version>-x86_64.AppImage (and its .sha256). Local
# only: nothing is published, tagged or uploaded. The Linux counterpart of tools/package.ps1.
#
#   tools/package-linux.sh              build Release with tools/build.sh, then package
#   tools/package-linux.sh --clean      delete build/cmake/linux-release first, then build and package
#   tools/package-linux.sh --skip-build package the existing Release build/cmake/linux-release/bin/alienation
#   tools/package-linux.sh --out-dir DIR  write the AppImage, .sha256 and symbols to DIR instead of dist/
#   tools/package-linux.sh --verify DIR check an existing AppDir
#
# The official AppImage is always Release. A RelWithDebInfo or stale build is refused before anything is staged.
#
# Needs patchelf, binutils, curl, git and dpkg (Debian/Ubuntu: licence texts come from the packages of the bundled
# libraries). Build on Ubuntu 20.04 (UbuntuBuild; elsewhere packaging/linux/ci-deps.sh): the glibc of the build host is
# the oldest one the AppImage runs on. GPU drivers, the Vulkan loader, X11/Wayland and glibc always come from the player's
# system. The AppImage runtime comes from tools/build-appimage-runtime.sh (docs/LINUX.md).
set -euo pipefail
[[ -z ${UB_RUN_ID:-} && -x /opt/ubuntu-build/bin/ub-run ]] && exec /opt/ubuntu-build/bin/ub-run --project aln --config release -- bash "$0" "$@"
root=$(cd -- "$(dirname -- "$0")/.." && pwd)
. "$root/tools/_linux_env.sh"
require_ub_run
skip_build=0 clean=0 verify_dir= out_dir=
while (($#)); do
    case $1 in
        --skip-build) skip_build=1 ;;
        --clean) clean=1 ;;
        --out-dir) out_dir=${2:?--out-dir needs a folder}; shift ;;
        --verify) verify_dir=$(cd -- "${2:?--verify needs a folder}" && pwd) || exit 2; shift ;;
        -h|--help) sed -n '2,16p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "Unknown option: $1" >&2; exit 2 ;;
    esac
    shift
done
if ((skip_build && clean)); then
    echo 'ERROR: --clean and --skip-build cannot be used together' >&2
    exit 2
fi
if [[ -n $out_dir ]]; then
    mkdir -p -- "$out_dir" && out_dir=$(cd -- "$out_dir" && pwd) || exit 2
fi
cd "$root"

step() { printf '\n==> %s\n' "$*"; }
die() { echo "ERROR: $*" >&2; exit 1; }

# The release baseline: Ubuntu 20.04. No shipped ELF may need a newer glibc.
max_glibc=2.31
# The AppStream ID: appimagetool and appimage.github.io read usr/share/metainfo/<desktop file name>.appdata.xml.
app_id=io.github.saulob.alienation_pc
desktop_file=$app_id.desktop
metainfo=usr/share/metainfo/$app_id.appdata.xml
appimagetool_version=1.9.1
appimagetool_sha256=ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0

# Libraries the player's system provides: glibc, the Vulkan loader and drivers, the display servers, audio daemons.
excluded='^(ld-linux.*|libc|libm|libdl|librt|libpthread|libresolv|libutil|libnsl|libanl|libcrypt|libmvec|libvulkan|libGL|libGLX|libGLdispatch|libEGL|libOpenGL|libgbm|libdrm.*|libX11|libX11-xcb|libxcb.*|libXau|libXdmcp|libXext|libXfixes|libXrender|libXi|libXcursor|libXrandr|libxkbcommon.*|libwayland-.*|libasound|libudev|libpulse.*|libpipewire.*|libdbus-1|libfontconfig|libOpenCL|libva.*|libvdpau|libnvidia-.*|libcuda|libz|libselinux|libpcre2-.*|libsystemd|libcap)\.so'
# Fallback copies, used only when the system's are older than the build's.
compat_libs='^(libstdc\+\+|libgcc_s)\.so'

forbidden_names='^(game|user|user_data|user_data\.migrating|online-instances|logs|cache|build|prepared|extracted|image|trophy|sce_sys|sce_module|eboot\.bin|param\.sfo|alienation\.ini|boot\.bin|content\.bin|image\.json|imports\.json|symbols)$'
forbidden_patterns='\.(pkg|pdb|debug|log|dmp|ini|bin|self|sprx|prx|elf|cpk|sfo|json|trp|spv|pipeline_cache|o|a|tmp|bak|sav|py|ps1|c|cpp|h)$'
glibc_parts='^(ld-linux.*|libc|libm|libdl|libpthread|librt|libresolv|libutil|libmvec|libanl|libnsl|libBrokenLocale|libthread_db|libnss_.*)\.so'

newer_than() { [[ $1 != "$2" && $(printf '%s\n' "$1" "$2" | sort -V | tail -1) == "$1" ]]; }
is_elf() { [[ $(head -c 4 -- "$1" | od -An -tx1 | tr -d ' ') == 7f454c46 ]]; }
# The GLIBC_ versions in the ELF's version-needs section: the dynamic loader refuses to start it without every one.
newest_glibc() {
    local needs
    needs=$(readelf --version-info -W -- "$1") || return 1
    awk '/^Version needs section/ {needs = 1; next} /^Version / {needs = 0} needs' <<<"$needs" |
        { grep -oE 'Name: GLIBC_[0-9]+(\.[0-9]+)*' || true; } | sed 's/^Name: GLIBC_//' | sort -V | tail -1
}
# Every ELF found by content (not by name or mode) must run on the baseline glibc.
check_glibc() { # label root files...
    local label=$1 base=$2 file newest
    shift 2
    for file in "$@"; do
        is_elf "$file" || continue
        newest=$(newest_glibc "$file") || { problem "unreadable ELF: ${file#"$base"/}"; continue; }
        printf '  %-40s glibc %s\n' "${file#"$base"/}" "${newest:-(none)}"
        if [[ -n $newest ]] && newer_than "$newest" "$max_glibc"; then
            problem "$label ${file#"$base"/} needs glibc $newest, newer than the $max_glibc baseline (build on Ubuntu 20.04)"
        fi
    done
}

check_appdir() { # dir [the AppImage file, whose runtime is an ELF too]
    local dir=$1 problems=0 item rel name needle needles found home home_pattern files=()
    problem() { echo "  $*" >&2; problems=$((problems + 1)); }
    needles=("$root" VisualStudio DEBUG_SAULO gow3 'God of War' referencias-ps4)
    # The home folder ends where letters and digits stop: /root is not in /var/roothome/, a folder the launcher names.
    home=${HOME:-/nonexistent-home}
    home=${home%/}
    home_pattern=$(LC_ALL=C sed 's/[^^]/[&]/g; s/\^/\\^/g' <<<"$home")'([^[:alnum:]]|$)'
    while IFS= read -r -d '' item; do
        rel=${item#"$dir"/}
        name=$(basename -- "$item")
        [[ $name =~ $forbidden_names ]] && problem "forbidden name: $rel"
        [[ $name =~ $glibc_parts ]] && problem "glibc must come from the player's system: $rel"
        [[ -f $item && ! -L $item ]] && files+=("$item")
        # RecompLauncher reads /recomplauncher.json from the AppImage: the one JSON file it may hold.
        if [[ $rel != usr/share/licenses/* && $rel != usr/share/doc/* && $rel != recomplauncher.json && -f $item &&
              $name =~ $forbidden_patterns ]]; then
            problem "forbidden file type: $rel"
        fi
        if [[ -f $item && ! -L $item ]]; then
            [[ $(head -c 4 -- "$item" | od -An -tx1 | tr -d ' ') == 7f434e54 ]] && problem "PS4 package: $rel"
            [[ $(head -c 4 -- "$item" | od -An -tx1 | tr -d ' ') == 4f153d1d ]] && problem "PS4 SELF: $rel"
            found=
            for needle in "${needles[@]}"; do
                grep -a -q -F -- "$needle" "$item" && { found=$needle; break; }
            done
            if [[ -z $found ]] && LC_ALL=C grep -a -q -E -- "$home_pattern" "$item"; then found=$home; fi
            [[ -z $found ]] || problem "local path or stale name '$found' in $rel"
        fi
    done < <(find "$dir" -mindepth 1 -print0)
    [[ -f $dir/recomplauncher.json && ! -L $dir/recomplauncher.json ]] ||
        problem 'recomplauncher.json is not a regular file at the AppDir root'
    grep -Eq '"format"[[:space:]]*:[[:space:]]*1[[:space:]]*[,}]' "$dir/recomplauncher.json" 2>/dev/null ||
        problem 'recomplauncher.json is not format 1'
    cmp -s "$root/recomplauncher.json" "$dir/recomplauncher.json" ||
        problem 'recomplauncher.json differs from the repository copy'
    for leaf in AppRun "$desktop_file" "usr/share/applications/$desktop_file" "$metainfo" alienation-pc.png \
                usr/share/icons/hicolor/256x256/apps/alienation-pc.png usr/bin/alienation \
                usr/bin/assets/launcher/header-art.png usr/bin/assets/launcher/sponsor-heart.png \
                usr/share/licenses/AlienationPC/THIRD-PARTY-LICENSES.txt \
                usr/share/licenses/AlienationPC/boost/LICENSE usr/share/licenses/AlienationPC/robin-map/LICENSE \
                usr/share/licenses/AlienationPC/VulkanMemoryAllocator/LICENSE \
                usr/share/licenses/AlienationPC/vulkan-headers/LICENSE \
                usr/share/licenses/AlienationPC/compiler-rt/LICENSE \
                usr/share/licenses/AlienationPC/NotoSansTC/LICENSE-NotoSansTC.txt usr/share/doc/AlienationPC/README.txt; do
        [[ -e $dir/$leaf ]] || problem "missing: $leaf"
    done
    # FFmpeg must be the LGPL build of gpu/ffmpeg.txt: a GPL one cannot ship with this GPL-2.0-only program.
    local lib
    for lib in "$dir"/usr/lib/libav*.so* "$dir"/usr/lib/libsw*.so*; do
        [[ -f $lib && ! -L $lib ]] || continue
        grep -a -q -F 'LGPL version 2.1 or later' "$lib" || problem "not the LGPL FFmpeg: ${lib#"$dir"/}"
        grep -a -q -F -- '--enable-gpl' "$lib" && problem "a GPL FFmpeg: ${lib#"$dir"/}"
    done
    # DT_RPATH, not DT_RUNPATH: a host LD_LIBRARY_PATH (Steam's runtime) must not replace the bundled libraries.
    local dynamic
    dynamic=$(readelf -d "$dir/usr/bin/alienation")
    grep -q '(RPATH).*\[\$ORIGIN/\.\./lib\]' <<<"$dynamic" ||
        problem 'usr/bin/alienation does not carry DT_RPATH $ORIGIN/../lib'
    grep -q '(RUNPATH)' <<<"$dynamic" && problem 'usr/bin/alienation carries a DT_RUNPATH'
    grep -q '(NEEDED).*\[libz\.so' <<<"$dynamic" && problem "usr/bin/alienation packs the scripts with the system's libz"
    readelf --dyn-syms -W "$dir/usr/bin/alienation" | awk '$7 != "UND" && $8 == "deflate" {found = 1} END {exit !found}' &&
        problem 'usr/bin/alienation gives its own zlib to the libraries of the system'
    for lib in "$dir"/usr/lib/*.so*; do
        dynamic=$(readelf -d "$lib")
        grep -q '(RUNPATH)' <<<"$dynamic" && problem "${lib#"$dir"/} carries a DT_RUNPATH"
    done
    local missing
    missing=$(env -u LD_LIBRARY_PATH ldd "$dir/usr/bin/alienation" | grep 'not found' || true)
    [[ -z $missing ]] || problem "unresolved libraries: $missing"
    echo "glibc needed by each ELF (baseline $max_glibc):"
    check_glibc 'the AppDir:' "$dir" "${files[@]}"
    (($# < 2)) || check_glibc 'the AppImage runtime:' "$(dirname -- "$2")" "$2"
    ((problems == 0)) || die "release check failed ($problems problem(s))"
    echo 'AppDir is clean'
}

# The runtime at the front of the AppImage is the reviewed one: its bytes up to the file system equal the runtime file,
# apart from the sections appimagetool fills (digest, update information, signature).
verify_embedded_runtime() { # appimage runtime
    local appimage=$1 runtime=$2 size offset work section start length masked=0
    size=$(stat -c %s -- "$runtime")
    offset=$("$appimage" --appimage-offset)
    [[ $offset == "$size" ]] || die "the AppImage's file system starts at $offset, the pinned runtime is $size bytes"
    work=$(mktemp -d)
    head -c "$size" -- "$appimage" > "$work/embedded"
    cp -- "$runtime" "$work/pinned"
    # readelf -S -W: name, type, address, then the file offset and size in hexadecimal.
    while read -r section start length; do
        for copy in embedded pinned; do
            dd if=/dev/zero of="$work/$copy" bs=1 seek=$((16#$start)) count=$((16#$length)) conv=notrunc status=none
        done
        masked=$((masked + 1))
    done < <(readelf -S -W -- "$work/pinned" | awk '{for (i = 1; i < NF - 3; i++) if ($i == ".digest_md5" || $i == ".upd_info" ||
        $i == ".sha256_sig" || $i == ".sig_key") print $i, $(i + 3), $(i + 4)}')
    ((masked > 0)) || { rm -rf -- "$work"; die 'the pinned runtime has none of the sections appimagetool fills'; }
    cmp -s -- "$work/embedded" "$work/pinned" || { rm -rf -- "$work"; die 'the runtime embedded in the AppImage is not the pinned runtime'; }
    rm -rf -- "$work"
    echo "Embedded runtime: the pinned runtime ($(sha256sum -- "$runtime" | cut -d' ' -f1)), $size bytes"
}

if [[ -n $verify_dir ]]; then
    check_appdir "$verify_dir"
    exit 0
fi

[[ $(uname -s) == Linux && $(uname -m) == x86_64 ]] || die 'Packaging needs Linux x86_64 (Windows: tools\package.ps1).'
for tool in patchelf objdump objcopy readelf strip curl dpkg dpkg-query ldd sha256sum; do
    command -v "$tool" >/dev/null || die "Missing $tool"
done
host_glibc=$(getconf GNU_LIBC_VERSION | cut -d' ' -f2)
newer_than "$host_glibc" "$max_glibc" &&
    die "This system has glibc $host_glibc. Release AppImages are built on Ubuntu 20.04 (glibc $max_glibc): UbuntuBuild, or see packaging/linux/ci-deps.sh."

version=$(sed -nE 's/^project\(alienation_pc VERSION ([0-9]+\.[0-9]+\.[0-9]+).*/\1/p' CMakeLists.txt)
[[ -n $version ]] || die 'project VERSION not found in CMakeLists.txt'
# The release date in the AppStream metadata: today (UTC) unless ALN_RELEASE_DATE gives the publication date.
release_date=${ALN_RELEASE_DATE:-$(date -u +%Y-%m-%d)}
[[ $release_date =~ ^[0-9]{4}-[0-9]{2}-[0-9]{2}$ ]] || die "ALN_RELEASE_DATE is not YYYY-MM-DD: $release_date"
name=AlienationPC-v$version-x86_64
build_dir=$root/build/cmake/linux-release
loader=$build_dir/bin/alienation
dist=${out_dir:-$root/dist}
work=$root/build/appimage
appdir=$work/AppDir
symbols=$dist/$name-symbols

step "Alienation PC $version - Linux AppImage (Release, local only)"
if ((!skip_build)); then
    build_args=(--config Release)
    ((clean)) && build_args+=(--clean)
    bash "$root/tools/build.sh" "${build_args[@]}"
fi
[[ -x $loader ]] || die "Missing $loader (run without --skip-build)"
bash "$root/tools/check-release-build.sh" "$build_dir" "$loader"

rm -rf "$appdir"
mkdir -p "$dist" "$symbols" "$appdir/usr/bin" "$appdir/usr/lib/compat" "$appdir/usr/share/licenses/AlienationPC" \
         "$appdir/usr/share/doc/AlienationPC" "$appdir/usr/share/applications" \
         "$appdir/usr/share/icons/hicolor/256x256/apps"
rm -f "$dist/$name.AppImage" "$dist/$name.AppImage.sha256"

step 'Staging alienation without debug information'
objcopy --only-keep-debug "$loader" "$symbols/alienation.debug"
objcopy --strip-debug --add-gnu-debuglink="$symbols/alienation.debug" "$loader" "$appdir/usr/bin/alienation"
chmod 755 "$appdir/usr/bin/alienation"

step 'Staging the launcher images'
install -d "$appdir/usr/bin/assets/launcher"
install -m644 assets/launcher/header-art.png "$appdir/usr/bin/assets/launcher/header-art.png"
install -m644 assets/launcher/sponsor-heart.png "$appdir/usr/bin/assets/launcher/sponsor-heart.png"

step 'Staging the libraries it loads'
declare -A seen=()
declare -A owners=()
bundle() {
    local elf=$1 line lib file
    while read -r line; do
        lib=$(awk '/=> \//{print $3}' <<<"$line")
        [[ -n $lib ]] || continue
        file=$(basename -- "$lib")
        [[ -n ${seen[$file]:-} ]] && continue
        seen[$file]=1
        [[ $file =~ $excluded ]] && continue
        if [[ $file =~ $compat_libs ]]; then
            install -m755 "$(readlink -f -- "$lib")" "$appdir/usr/lib/compat/$file"
        else
            install -m755 "$(readlink -f -- "$lib")" "$appdir/usr/lib/$file"
            bundle "$lib"
        fi
        owners[$file]=$lib
    done < <(env -u LD_LIBRARY_PATH ldd "$elf")
}
bundle "$loader"
for lib in "$appdir"/usr/lib/*.so*; do
    strip --strip-unneeded "$lib"
    patchelf --remove-rpath "$lib"
    patchelf --force-rpath --set-rpath '$ORIGIN' "$lib"
done
strip --strip-unneeded "$appdir"/usr/lib/compat/*.so* 2>/dev/null || true
# DT_RPATH (not RUNPATH) is inherited by the libraries' own dependencies and wins over LD_LIBRARY_PATH.
# patchelf rewrites an existing DT_RUNPATH in place even with --force-rpath, so the build's one goes first.
patchelf --remove-rpath "$appdir/usr/bin/alienation"
patchelf --force-rpath --set-rpath '$ORIGIN/../lib' "$appdir/usr/bin/alienation"
echo "Bundled: $(cd "$appdir/usr/lib" && ls -- *.so* | tr '\n' ' ')"
echo "Fallback: $(cd "$appdir/usr/lib/compat" && ls -- *.so* | tr '\n' ' ')"

step 'Staging AppRun, desktop entry, icon, licences, README and recomplauncher.json'
glibcxx_need=$(objdump -T "$appdir/usr/bin/alienation" "$appdir"/usr/lib/*.so* | grep -o 'GLIBCXX_3\.4\.[0-9]*' |
               sed 's/.*\.//' | sort -n | tail -1)
gcc_need=$(objdump -T "$appdir/usr/bin/alienation" "$appdir"/usr/lib/*.so* | grep -o 'GCC_[0-9][0-9.]*' |
           sed 's/^GCC_//; s/\..*//' | sort -n | tail -1)
sed "s/@GLIBCXX_NEED@/${glibcxx_need:-0}/g; s/@GCC_NEED@/${gcc_need:-0}/g" \
    packaging/linux/AppRun > "$appdir/AppRun"
chmod 755 "$appdir/AppRun"
install -m644 "packaging/linux/$desktop_file" "$appdir/$desktop_file"
install -m644 "packaging/linux/$desktop_file" "$appdir/usr/share/applications/$desktop_file"
install -m644 packaging/icons/app-icon-256.png "$appdir/alienation-pc.png"
install -m644 packaging/icons/app-icon-256.png "$appdir/usr/share/icons/hicolor/256x256/apps/alienation-pc.png"
ln -s alienation-pc.png "$appdir/.DirIcon"
desktop-file-validate "$appdir/$desktop_file" || die "$desktop_file does not validate"
install -d "$appdir/usr/share/metainfo"
sed "s/@VERSION@/$version/; s/@DATE@/$release_date/" "packaging/linux/$app_id.appdata.xml" > "$appdir/$metainfo"
grep -q "<release version=\"$version\" date=\"$release_date\"/>" "$appdir/$metainfo" || die 'the metainfo has no release entry'
if command -v appstreamcli >/dev/null; then
    appstreamcli validate --no-net "$appdir/$metainfo" || die "$metainfo does not validate"
fi
sed "s/@VERSION@/$version/" packaging/README-linux.txt > "$appdir/usr/share/doc/AlienationPC/README.txt"
install -m644 recomplauncher.json "$appdir/recomplauncher.json"

licenses=$appdir/usr/share/licenses/AlienationPC
install -m644 LICENSE "$licenses/LICENSE.txt"
install -m644 packaging/licenses/THIRD-PARTY-LICENSES.txt "$licenses/"
declare -A built_in=(
    [shadPS4]=gpu/shadps4/LICENSE [sirit]=gpu/third_party/sirit/LICENSE.txt
    [SPIRV-Headers]=gpu/third_party/sirit/externals/SPIRV-Headers/LICENSE [half]=gpu/third_party/half/LICENSE.txt
    [SMAA]=gpu/shadps4/video_core/host_shaders/smaa/LICENSE.txt [DejaVu]=gpu/third_party/fonts/LICENSE-DejaVu.txt
    [NotoSans]=third_party/fonts/LICENSE-NotoSans.txt [NotoSansTC]=third_party/fonts/LICENSE-NotoSansTC.txt
    [imgui]=gpu/third_party/imgui/LICENSE.txt [magic_enum]=gpu/third_party/magic_enum/LICENSE
    [miniz]=gpu/third_party/miniz/LICENSE [nanosvg]=launcher/third_party/nanosvg/LICENSE.txt
    [xbyak]=gpu/third_party/xbyak/COPYRIGHT
    [boost]=packaging/licenses/boost/LICENSE [robin-map]=packaging/licenses/robin-map/LICENSE
    [VulkanMemoryAllocator]=packaging/licenses/VulkanMemoryAllocator/LICENSE
    [vulkan-headers]=packaging/licenses/vulkan-headers/LICENSE
    [compiler-rt]=packaging/licenses/compiler-rt/LICENSE)
for component in "${!built_in[@]}"; do
    [[ -s ${built_in[$component]} ]] || die "Missing or empty licence file: ${built_in[$component]}"
    mkdir -p "$licenses/$component"
    install -m644 "${built_in[$component]}" "$licenses/$component/"
done
# The licence texts of the distribution packages the bundled libraries come from, or of the sources
# packaging/linux/ci-deps.sh built them from (it installs those texts in /usr/local/share/licenses/<component>).
declare -A source_built=([libSDL3]=SDL3 [libfmt]=fmt [libZydis]=zydis [libZycore]=zydis [libxxhash]=xxhash
                         [libcrypto]=openssl [libssl]=openssl [libavcodec]=ffmpeg [libavformat]=ffmpeg
                         [libavutil]=ffmpeg [libswscale]=ffmpeg [libswresample]=ffmpeg)
manifest=$licenses/SYSTEM-PACKAGES.txt
{
    echo "Libraries bundled in the AppImage, with the Ubuntu packages or sources they come from and their licence texts."
    echo "Libraries and drivers the player's system provides (glibc, Vulkan, X11/Wayland, audio) are not bundled."
    echo
    echo "Compiled in (headers or runtime, no shared library):"
    echo "  boost 1.83.0 (BSL-1.0) boost/"
    echo "  tsl robin-map 1.2.1 (MIT) robin-map/"
    echo "  Vulkan Memory Allocator 3.4.0 (MIT) VulkanMemoryAllocator/"
    echo "  Vulkan headers 1.4.350.1 (Apache-2.0 OR MIT) vulkan-headers/"
    echo "  zlib $(dpkg-query -W -f='${Version}' zlib1g-dev) (Zlib) system/zlib1g-dev/"
    echo "  LLVM compiler-rt builtins from the Clang 20 toolchain (Apache-2.0 WITH LLVM-exception) compiler-rt/"
} > "$manifest"
mkdir -p "$licenses/system/zlib1g-dev"
install -m644 /usr/share/doc/zlib1g-dev/copyright "$licenses/system/zlib1g-dev/copyright"
for lib in $(cd "$appdir/usr/lib" && ls -- *.so* compat/*.so* 2>/dev/null | sed 's|.*/||' | sort -u); do
    path=${owners[$lib]:-}
    [[ -n $path ]] || continue
    # dpkg knows a file by one name only, which on a merged-/usr system may be either of these.
    package=$(dpkg-query -S "$(readlink -f -- "$path")" "$path" 2>/dev/null | head -1 | cut -d: -f1 || true)
    if [[ -n $package ]]; then
        version_of=$(dpkg-query -W -f='${Version}' "$package")
        mkdir -p "$licenses/system/$package"
        install -m644 "/usr/share/doc/$package/copyright" "$licenses/system/$package/copyright"
        printf '\n%s (%s %s)\n  Licence text: licenses/system/%s/copyright\n' "$lib" "$package" "$version_of" "$package" >> "$manifest"
    elif component=${source_built[${lib%%.so*}]:-} && [[ -n $component && $(readlink -f -- "$path") == /usr/local/lib/* ]]; then
        texts=()
        for text in /usr/local/share/licenses/"$component"/*; do [[ $text == *.stamp ]] || texts+=("$text"); done
        ((${#texts[@]})) && [[ -f ${texts[0]} ]] || die "No licence text in /usr/local/share/licenses/$component (UbuntuBuild: ub-doctor checks it; elsewhere run packaging/linux/ci-deps.sh)"
        mkdir -p "$licenses/system/$component"
        install -m644 "${texts[@]}" "$licenses/system/$component/"
        printf '\n%s (%s, built from source by packaging/linux/ci-deps.sh)\n  Licence text: licenses/system/%s/\n' \
            "$lib" "$component" "$component" >> "$manifest"
    else
        die "No package owns $path: add its licence handling to tools/package-linux.sh"
    fi
done

step 'Checking the AppDir'
check_appdir "$appdir"

step 'Writing the AppImage'
tool=$work/appimagetool-$appimagetool_version-x86_64.AppImage
fetch_pinned "https://github.com/AppImage/appimagetool/releases/download/$appimagetool_version/appimagetool-x86_64.AppImage" \
    "$tool" "$appimagetool_sha256" || die 'appimagetool is not available'
chmod 755 "$tool"
# appimagetool would otherwise download the unpinned "continuous" runtime.
runtime=$work/runtime-aln-x86_64
bash tools/build-appimage-runtime.sh "$runtime" "$work/appimage-runtime"
ARCH=x86_64 "$tool" --appimage-extract-and-run --runtime-file "$runtime" "$appdir" "$dist/$name.AppImage.new" \
    >"$work/appimagetool.log" 2>&1 || { cat "$work/appimagetool.log" >&2; die 'appimagetool failed'; }
chmod 755 "$dist/$name.AppImage.new"
bash tools/build-appimage-runtime.sh --check "$dist/$name.AppImage.new"
verify_embedded_runtime "$dist/$name.AppImage.new" "$runtime"

step 'Checking the contents of the written AppImage'
rm -rf "$work/written"
mkdir -p "$work/written"
(cd "$work/written" && "$dist/$name.AppImage.new" --appimage-extract >/dev/null)
check_appdir "$work/written/squashfs-root" "$dist/$name.AppImage.new"
rm -rf "$work/written"
mv -f "$dist/$name.AppImage.new" "$dist/$name.AppImage"
(cd "$dist" && sha256sum "$name.AppImage" > "$name.AppImage.sha256")

printf '\nAPPIMAGE READY (nothing was published)\n'
printf '  AppImage: %s (%s)\n' "$dist/$name.AppImage" "$(du -h "$dist/$name.AppImage" | cut -f1)"
printf '  SHA-256:  %s\n' "$(cut -d' ' -f1 "$dist/$name.AppImage.sha256")"
printf '  Symbols:  %s (not in the package)\n' "$symbols/alienation.debug"
