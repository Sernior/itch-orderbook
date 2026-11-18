#!/usr/bin/env bash
# Downloads a trading day of NASDAQ TotalView-ITCH 5.0 into data/ and checks it. Safe to run
# again: it skips what is already there and complete.
#
# Usage: scripts/fetch_data.sh [day]
#   12302019 (default): the reference day, 2019-12-30. 3.5 GB download, 8.25 GB on disk.
#   01302019: the second day the measurements use, 2019-01-30. 4.8 GB download, 11.2 GB on disk.
set -euo pipefail

cd "$(dirname "$0")/.."
DAY=${1:-12302019}
case "$DAY" in
    12302019)
        GZ_BYTES=3524013057    # published size of the archive
        RAW_BYTES=8251407909   # 268,744,780 messages, checked with itch_count
        ;;
    01302019)
        GZ_BYTES=4764426091
        RAW_BYTES=11245883092  # 368,366,634 messages, checked with itch_check
        ;;
    *)
        echo "fetch_data: unknown day $DAY (known: 12302019, 01302019)" >&2
        exit 2
        ;;
esac
URL="https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/$DAY.NASDAQ_ITCH50.gz"
GZ=data/$DAY.NASDAQ_ITCH50.gz
RAW=data/$DAY.NASDAQ_ITCH50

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
echo "fetch_data: done. Check the content with: build/gcc-release/itch_check $RAW"
