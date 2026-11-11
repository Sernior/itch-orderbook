#!/usr/bin/env bash
# Downloads the reference trading day (NASDAQ TotalView-ITCH 5.0, 2019-12-30) into data/ and
# checks it. About 3.5 GB to download and 8.25 GB once decompressed. Safe to run again: it skips
# what is already there and complete.
#
# Usage: scripts/fetch_data.sh
set -euo pipefail

cd "$(dirname "$0")/.."
URL='https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/12302019.NASDAQ_ITCH50.gz'
GZ=data/12302019.NASDAQ_ITCH50.gz
RAW=data/12302019.NASDAQ_ITCH50
GZ_BYTES=3524013057    # published size of the archive
RAW_BYTES=8251407909   # 268,744,780 messages, checked with itch_count

size() { stat --dereference -c %s "$1"; }

mkdir -p data
if [[ -f "$RAW" && "$(size "$RAW")" == "$RAW_BYTES" ]]; then
    echo "fetch_data: $RAW already present ($RAW_BYTES bytes)"
    exit 0
fi

if [[ ! -f "$GZ" || "$(size "$GZ")" != "$GZ_BYTES" ]]; then
    echo "fetch_data: downloading $URL"
    curl --fail --location --continue-at - --output "$GZ" "$URL"
fi
if [[ "$(size "$GZ")" != "$GZ_BYTES" ]]; then
    echo "fetch_data: $GZ has $(size "$GZ") bytes, expected $GZ_BYTES" >&2
    exit 1
fi

# NASDAQ's published md5sum file is not reachable, so integrity is checked with gzip's own CRC.
echo "fetch_data: checking the archive"
gzip --test "$GZ"

echo "fetch_data: decompressing"
gzip --decompress --keep --stdout "$GZ" > "$RAW.part"
mv "$RAW.part" "$RAW"
if [[ "$(size "$RAW")" != "$RAW_BYTES" ]]; then
    echo "fetch_data: $RAW has $(size "$RAW") bytes, expected $RAW_BYTES" >&2
    exit 1
fi
echo "fetch_data: done. Check the content with: build/gcc-release/itch_count $RAW"
