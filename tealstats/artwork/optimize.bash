#!/usr/bin/env bash

set -euo pipefail

DIR="${1:-.}"
JOBS="${2:-$(nproc)}"

declare -A packages=(
    [oxipng]=oxipng
    [ect]=efficient-compression-tool
    [jpegoptim]=jpegoptim
    [cwebp]=libwebp
    [avifenc]=libavif
    [parallel]=parallel
)

missing=()
missing_packages=()

for tool in "${!packages[@]}"; do
    if ! command -v "$tool" &>/dev/null; then
        missing+=("$tool")
        missing_packages+=("${packages[$tool]}")
    fi
done

if ((${#missing[@]})); then
    if command -v nix-shell &>/dev/null; then
        printf 'Missing tools: %s\n' "${missing[*]}"
        exec nix-shell -p "${missing_packages[@]}" --run \
            "exec bash $(printf '%q' "$(realpath "$0")") $(printf '%q ' "$DIR" "$JOBS")"
    fi

    printf 'Error: missing tools: %s\n' "${missing[*]}" >&2
    exit 1
fi

if ! [[ "$JOBS" =~ ^[1-9][0-9]*$ ]]; then
    echo "Error: core count must be a positive integer." >&2
    exit 1
fi

format_size() {
    numfmt --to=iec-i --suffix=B "$1"
}

optimize() {
    local file="$1"
    local tmp
    local before after

    before=$(stat -c%s "$file")

    case "${file,,}" in
        *.png)
            oxipng -o 6 --strip safe "$file" >/dev/null 2>&1 || return 1
            ect -9 "$file" >/dev/null 2>&1 || return 1
            ;;
        *.jpg|*.jpeg)
            jpegoptim --strip-all --all-progressive "$file" >/dev/null 2>&1 || return 1
            ;;
        *.webp)
            tmp="${file}.tmp.webp"
            if cwebp -lossless -z 9 "$file" -o "$tmp" >/dev/null 2>&1; then
                after=$(stat -c%s "$tmp")
                if ((after < before)); then
                    mv "$tmp" "$file"
                else
                    rm -f "$tmp"
                fi
            else
                rm -f "$tmp"
                return 1
            fi
            ;;
        *.avif)
            tmp="${file}.tmp.avif"
            if avifenc --lossless "$file" "$tmp" >/dev/null 2>&1; then
                after=$(stat -c%s "$tmp")
                if ((after < before)); then
                    mv "$tmp" "$file"
                else
                    rm -f "$tmp"
                fi
            else
                rm -f "$tmp"
                return 1
            fi
            ;;
    esac
}

export -f optimize

mapfile -d '' files < <(
    find "$DIR" -type f \( \
        -iname '*.png' -o \
        -iname '*.jpg' -o \
        -iname '*.jpeg' -o \
        -iname '*.webp' -o \
        -iname '*.avif' \
    \) -print0
)

total=${#files[@]}

original_size=0
for file in "${files[@]}"; do
    size=$(stat -c%s "$file")
    original_size=$((original_size + size))
done

echo "Images: $total"
echo "Workers: $JOBS"
echo "Original size: $(format_size "$original_size")"
echo

failed_file=$(mktemp)
trap 'rm -f "$failed_file"' EXIT

export failed_file
export -f optimize

printf '%s\0' "${files[@]}" |
    parallel \
        --null \
        --jobs "$JOBS" \
        --bar \
        --halt never \
        'optimize {} || printf "%s\0" {} >> "$failed_file"'

final_size=0
for file in "${files[@]}"; do
    size=$(stat -c%s "$file")
    final_size=$((final_size + size))
done

failed=$(tr -cd '\0' < "$failed_file" | wc -c)
saved=$((original_size - final_size))

echo
echo "Optimization complete!"
echo "----------------------"
echo "Images:  $total"
echo "Failed:  $failed"
echo "Before:  $(format_size "$original_size")"
echo "After:   $(format_size "$final_size")"

if ((saved >= 0)); then
    echo "Saved:   $(format_size "$saved")"
else
    echo "Added:   $(format_size "$((-saved))")"
fi

if ((original_size > 0)); then
    printf 'Change:  %.2f%%\n' \
        "$(awk -v s="$saved" -v t="$original_size" 'BEGIN { print s * 100 / t }')"
fi
