#!/usr/bin/env bash
# 목적: Linux x64 public release directory를 binary, legal file, vcpkg notice와 manifest로 조립
# 입력: <worker|desktop> <build-dir> <legal-dir> <version> <source-revision> <vcpkg-baseline> <destination> [triplet]
# 출력: destination directory와 artifact-manifest.sha256; 검증 실패 시 destination을 남기지 않고 non-zero 종료
set -euo pipefail

if [[ $# -lt 7 || $# -gt 8 ]]; then
  echo "usage: $0 <worker|desktop> <build-dir> <legal-dir> <version> <source-revision> <vcpkg-baseline> <destination> [triplet]" >&2
  exit 2
fi

profile=$1
build_dir=$(realpath "$2")
legal_dir=$(realpath "$3")
version=$4
source_rev=$5
baseline=$6
dest=$7
triplet=${8:-x64-linux}
installed="$build_dir/vcpkg_installed"

case $profile in
  worker)
    binary="$build_dir/src/worker/flexraw-worker"
    artifact=flexraw-worker
    # Worker는 system C/C++ runtime 외 dynamic dependency를 허용하지 않는다.
    system_pattern='^$'
    ;;
  desktop)
    binary="$build_dir/flexraw"
    artifact=flexraw
    # Desktop은 X11 display 연결에 필요한 system xcb/xkbcommon library만 추가로 허용한다.
    system_pattern='^(libxcb(-[a-z0-9-]+)?\.so\.[0-9]+|libxkbcommon(-x11)?\.so\.0|libXau\.so\.6|libXdmcp\.so\.6)$'
    ;;
  *)
    echo "unknown profile: $profile (expected worker or desktop)" >&2
    exit 2
    ;;
esac

[[ $version =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || { echo "invalid version: $version" >&2; exit 1; }
[[ $source_rev =~ ^[0-9a-fA-F]{40}$ ]] || { echo "invalid source revision: $source_rev" >&2; exit 1; }
[[ $baseline =~ ^[0-9a-fA-F]{40}$ ]] || { echo "invalid vcpkg baseline: $baseline" >&2; exit 1; }
[[ -x $binary ]] || { echo "release binary is missing: $binary" >&2; exit 1; }
[[ -f $installed/vcpkg/status ]] || { echo "vcpkg status is missing: $installed/vcpkg/status" >&2; exit 1; }
[[ ! -e $dest ]] || { echo "destination already exists: $dest" >&2; exit 1; }
for f in LICENSE THIRD_PARTY_LICENSES.md source-offer-or-link.txt; do
  [[ -s $legal_dir/$f ]] || { echo "required legal file is missing or empty: $f" >&2; exit 1; }
done

base_pattern='^(linux-vdso\.so\.1|libstdc\+\+\.so\.6|libm\.so\.6|libgcc_s\.so\.1|libc\.so\.6|/lib64/ld-linux-x86-64\.so\.2)$'
mapfile -t dynamic < <(ldd "$binary" | awk '{print $1}' | LC_ALL=C sort -u)
system_libraries=()
for lib in "${dynamic[@]}"; do
  [[ $lib =~ $base_pattern ]] && continue
  if [[ $lib =~ $system_pattern ]]; then
    system_libraries+=("$lib")
    continue
  fi
  echo "unexpected dynamic dependency: $lib" >&2
  exit 1
done

# vcpkg host build tool과 test-only dependency는 release binary에 link되지 않는다.
excluded=" gtest vcpkg-cmake vcpkg-cmake-config vcpkg-cmake-get-vars vcpkg-tool-meson vcpkg-make "
mapfile -t packages < <(awk -v RS= '
  /(^|\n)Package:/ && !/(^|\n)Feature:/ && /(^|\n)Status: install ok installed/ {
    p=""; v="";
    n=split($0, L, "\n");
    for (i=1;i<=n;i++) { if (L[i] ~ /^Package: /) p=substr(L[i],10); if (L[i] ~ /^Version: /) v=substr(L[i],10) }
    print p "\t" v
  }' "$installed/vcpkg/status" | LC_ALL=C sort -u)

mkdir -p "$dest"
trap 'rm -rf "$dest"' ERR
install -m 0755 "$binary" "$dest/$artifact"
for f in LICENSE THIRD_PARTY_LICENSES.md source-offer-or-link.txt; do cp "$legal_dir/$f" "$dest/$f"; done
mkdir -p "$dest/licenses/vcpkg"
: > "$dest/notice-manifest.tsv"
owners=()
for entry in "${packages[@]}"; do
  name=${entry%%$'\t'*}
  ver=${entry#*$'\t'}
  [[ $excluded == *" $name "* ]] && continue
  share="$installed/$triplet/share/$name"
  if [[ ! -f $share/copyright ]]; then
    list=$(ls "$installed"/vcpkg/info/"${name}"_*_"$triplet".list)
    if grep -Eq '\.(a|so)(\.[0-9]+)*$' "$list"; then
      echo "copyright is missing for linked package: $name" >&2
      exit 1
    fi
    # Linux system library stub port(libiconv, opengl 등)는 vcpkg library를 link하지 않는다.
    printf '%s\t%s\t%s\t%s\n' "$name" "$ver" "system-provided; no vcpkg library linked" "" >> "$dest/notice-manifest.tsv"
    continue
  fi
  mkdir -p "$dest/licenses/vcpkg/$name"
  cp "$share/copyright" "$dest/licenses/vcpkg/$name/copyright.txt"
  spdx=""
  if [[ -f $share/vcpkg.spdx.json ]]; then
    cp "$share/vcpkg.spdx.json" "$dest/licenses/vcpkg/$name/vcpkg.spdx.json"
    spdx="licenses/vcpkg/$name/vcpkg.spdx.json"
  fi
  printf '%s\t%s\t%s\t%s\n' "$name" "$ver" "licenses/vcpkg/$name/copyright.txt" "$spdx" >> "$dest/notice-manifest.tsv"
  owners+=("$name")
done
(IFS=,; printf '%s\t%s\n' "$artifact" "${owners[*]}") > "$dest/artifact-owners.tsv"

glibc=$(objdump -T "$binary" | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -1)
system_json=""
for lib in "${system_libraries[@]}"; do system_json+="${system_json:+, }\"$lib\""; done
cat > "$dest/release-metadata.json" <<JSON
{
  "profile": "public-agpl",
  "artifact": "$profile",
  "version": "$version",
  "sourceRevision": "${source_rev,,}",
  "vcpkgBaseline": "${baseline,,}",
  "triplet": "$triplet",
  "linkage": "static vcpkg dependencies; dynamic system libraries only",
  "minimumGlibcSymbol": "$glibc",
  "systemLibraries": [$system_json]
}
JSON

(cd "$dest" && find . -type f ! -name artifact-manifest.sha256 -printf '%P\n' | LC_ALL=C sort | xargs -d '\n' sha256sum) \
  > "$dest/artifact-manifest.sha256"
trap - ERR
echo "Finalized public Linux $profile package: $dest"
echo "Runtime package notices collected: ${#owners[@]}"
echo "System libraries: ${#system_libraries[@]}"
echo "Minimum glibc symbol: $glibc"
