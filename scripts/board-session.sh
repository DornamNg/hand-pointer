#!/usr/bin/env bash
#
# The acceptance run for the CV10 rig: shoot the board in several placements,
# check each one, then decide from all of them together.
#
# One placement is a screening test, not an answer. Near the optical axis the
# two coefficient mappings share their first two terms and reproject to the same
# 0.13 px; only views that reach past 50 deg separate them. Conversely a single
# view off to the side can land on a lucky fit. What actually settles the
# question is that independent placements pick the same hypothesis, so this
# script refuses to call a session PASS on one view alone.
#
# Exit codes: 0 pass, 1 fail, 2 usage, 3 inconclusive, 4 no data.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
REPO="$(cd "$ROOT/.." && pwd)"
BUILD="${BUILD:-$REPO/build/hand-pointer}"
CAPTURE_SCRIPT="${CAPTURE_SCRIPT:-$ROOT/scripts/android-capture.sh}"
CHECK_BIN="${CHECK_BIN:-$BUILD/hand-pointer-calib-check}"
SESSIONS_ROOT="${SESSIONS_ROOT:-$REPO/captures}"

# An override counts as relative to the project, not to wherever the caller was
# standing when they ran it.
resolve() { case "$1" in /*) printf '%s' "$1" ;; *) printf '%s/%s' "$2" "$1" ;; esac; }

POSITIONS="center,left-edge,right-edge"
FRAMES=200
NAME="board-$(date +%Y%m%d-%H%M%S)"
DEVICE="/dev/video2"
USE_SU="${USE_SU:-0}"
SKIP_BUILD=0
CHECK_ONLY=0
DRY_RUN=0
PAUSE="auto"
SESSION=""
COLUMNS=9
ROWS=6
SQUARE_MM=25
CALIBRATION="dataset/calibration/calibration.bin"
MIN_DISCRIMINATIVE=1
FAIL_FAST=0

usage() {
    cat <<EOF
usage: $(basename "$0") [options]

Shoots the checkerboard in several placements, checks each capture, and reports
one verdict for the session.

  --positions LIST   comma separated placements
                     (default $POSITIONS)
  --frames N         frames per capture (default 200)
  --name NAME        session name (default board-<timestamp>)
  --out DIR          root for sessions (default ../captures)
  --device PATH      V4L2 node on the device (default /dev/video2)
  --su               capture through su (needed when /dev/video* is 0660)
  --skip-build       reuse the existing probe binary
  --board RxC        inner corners, e.g. 9x6 (default ${COLUMNS}x${ROWS})
  --square-mm MM     printed square size (default $SQUARE_MM)
  --calibration FILE CV10 calibration.bin
                     (default $CALIBRATION)
  --min-discriminative N
                     how many placements must actually separate the mappings
                     before the session counts as decided (default $MIN_DISCRIMINATIVE)
  --check-only       do not capture; re-check the datasets already in the session
  --session DIR      work on an existing session directory
  --no-pause         do not wait for Enter between placements
  --fail-fast        stop at the first placement that fails
  --dry-run          print what would run
  -h, --help         show this message
EOF
}

while (( $# > 0 )); do
    case "$1" in
        --positions)   POSITIONS="${2-}"; shift 2 ;;
        --frames)      FRAMES="${2:?--frames needs a value}"; shift 2 ;;
        --name)        NAME="${2:?--name needs a value}"; shift 2 ;;
        --out)         SESSIONS_ROOT="${2:?--out needs a value}"; shift 2 ;;
        --device)      DEVICE="${2:?--device needs a value}"; shift 2 ;;
        --su)          USE_SU=1; shift ;;
        --skip-build)  SKIP_BUILD=1; shift ;;
        --board)       COLUMNS="${2%%x*}"; ROWS="${2##*x}"; shift 2 ;;
        --square-mm)   SQUARE_MM="${2:?--square-mm needs a value}"; shift 2 ;;
        --calibration) CALIBRATION="${2:?--calibration needs a value}"; shift 2 ;;
        --min-discriminative) MIN_DISCRIMINATIVE="${2:?needs a value}"; shift 2 ;;
        --check-only)  CHECK_ONLY=1; shift ;;
        --session)     SESSION="${2:?--session needs a value}"; shift 2 ;;
        --no-pause)    PAUSE="never"; shift ;;
        --pause)       PAUSE="always"; shift ;;
        --fail-fast)   FAIL_FAST=1; shift ;;
        --dry-run)     DRY_RUN=1; shift ;;
        -h|--help)     usage; exit 0 ;;
        *)             printf 'unknown option: %s\n\n' "$1" >&2; usage >&2; exit 2 ;;
    esac
done

if [[ ! "$COLUMNS" =~ ^[0-9]+$ || ! "$ROWS" =~ ^[0-9]+$ ]]; then
    printf -- '--board wants RxC (for example 9x6), got %sx%s\n' \
        "$COLUMNS" "$ROWS" >&2
    exit 2
fi

CALIBRATION="$(resolve "$CALIBRATION" "$ROOT")"
if [[ -n "$SESSION" ]]; then
    SESSION="$(resolve "$SESSION" "$SESSIONS_ROOT")"
else
    SESSION="$(resolve "$NAME" "$SESSIONS_ROOT")"
fi
CAPTURE_SCRIPT="$(resolve "$CAPTURE_SCRIPT" "$ROOT")"
CHECK_BIN="$(resolve "$CHECK_BIN" "$REPO")"

if (( ! CHECK_ONLY )); then
    [[ -x "$CAPTURE_SCRIPT" ]] || {
        printf 'missing capture script: %s\n' "$CAPTURE_SCRIPT" >&2; exit 1; }
fi
[[ -x "$CHECK_BIN" ]] || {
    printf 'missing checker: %s\n' "$CHECK_BIN" >&2
    printf 'build it first: cmake --build %s\n' "$BUILD" >&2
    exit 1
}
[[ -f "$CALIBRATION" ]] || {
    printf 'missing calibration: %s\n' "$CALIBRATION" >&2; exit 1; }

CAPTURES="$SESSION/captures"
LOGS="$SESSION/logs"
TSV="$SESSION/summary.tsv"
REPORT="$SESSION/summary.md"

IFS=',' read -r -a PLACEMENTS <<< "$POSITIONS"
TOTAL=${#PLACEMENTS[@]}
if (( TOTAL == 0 )); then
    printf -- '--positions is empty\n' >&2
    exit 2
fi

printf 'session      %s\n' "$SESSION"
printf 'calibration  %s\n' "$CALIBRATION"
printf 'board        %sx%s inner corners, %s mm squares\n' \
    "$COLUMNS" "$ROWS" "$SQUARE_MM"
printf 'placements   %s\n' "${PLACEMENTS[*]}"
(( CHECK_ONLY )) && printf 'mode         check-only\n'
(( DRY_RUN )) && printf 'mode         dry-run\n'

if (( ! DRY_RUN )); then
    mkdir -p "$CAPTURES" "$LOGS"
    printf 'position\tstatus\tframe\tfield_deg\tleft_corners\tboard_corners\tleft_p95\tleft_margin\tleft_verdict\tmapping\thandedness\tdirection\tright_p95\tright_margin\tright_verdict\tdataset\n' > "$TSV"
fi

placement_hint() {
    case "$1" in
        center)
            printf '画面正中，板面正对镜头，距离 0.25-0.35 m' ;;
        left-edge)
            printf '推到画面左侧，远端伸到画面边缘（最外角点 >= 50°）' ;;
        right-edge)
            printf '推到画面右侧，远端伸到画面边缘（最外角点 >= 50°）' ;;
        top-edge)
            printf '推到画面上方，远端伸到画面边缘（最外角点 >= 50°）' ;;
        bottom-edge)
            printf '推到画面下方，远端伸到画面边缘（最外角点 >= 50°）' ;;
        *)
            printf '把板子摆到 %s 这个位置，远端尽量伸到画面边缘' "$1" ;;
    esac
}

maybe_pause() {
    if [[ "$PAUSE" == "always" ]] ||
       { [[ "$PAUSE" == "auto" ]] && [[ -t 0 ]]; }; then
        printf '\n  %s\n  摆好后按 Enter 开始采集（输入 s 跳过）: ' "$1"
        read -r answer
        if [[ "$answer" == "s" ]]; then
            return 1
        fi
    fi
    return 0
}

# Reads one key out of the checker's "== summary ==" block. The block is a
# contract; the human-readable tables above it are not.
summary_value() {
    awk -v want="$2" '
        /^== summary ==$/ { block = 1; next }
        block {
            eq = index($0, "=")
            if (eq > 1 && substr($0, 1, eq - 1) == want) {
                print substr($0, eq + 1)
                exit
            }
        }
    ' "$1"
}

declare -a R_POS=() R_STATUS=() R_FRAME=() R_FIELD=() R_CORNERS=() R_BOARD=()
declare -a R_P95=() R_MARGIN=() R_VERDICT=() R_HAND=() R_DIR=()
declare -a R_RP95=() R_RMARGIN=() R_RVERDICT=() R_DATASET=() R_MAPPING=()

first_capture=1
index=0
for placement in "${PLACEMENTS[@]}"; do
    index=$((index + 1))
    printf '\n[%d/%d] %s\n' "$index" "$TOTAL" "$placement"

    dataset="$CAPTURES/board-$placement.hvrds"
    capture_log="$LOGS/board-$placement.capture.log"
    check_log="$LOGS/board-$placement.check.log"

    status=""
    if (( CHECK_ONLY )); then
        if [[ ! -f "$dataset" && -f "$CAPTURES/$placement.hvrds" ]]; then
            dataset="$CAPTURES/$placement.hvrds"
        fi
        if [[ ! -f "$dataset" ]]; then
            printf '      no dataset at %s\n' "$dataset" >&2
            status="missing"
        fi
    else
        if ! maybe_pause "$(placement_hint "$placement")"; then
            status="skipped"
        else
            capture_args=(--frames "$FRAMES" --name "board-$placement"
                          --device "$DEVICE" --out "$CAPTURES")
            (( USE_SU )) && capture_args+=(--su)
            (( SKIP_BUILD || ! first_capture )) && capture_args+=(--skip-build)
            (( DRY_RUN )) && capture_args+=(--dry-run)
            build_note=""
            if (( first_capture )); then build_note=" (building)"; fi
            printf '      capture:%s\n' "$build_note"

            if (( DRY_RUN )); then
                printf '+ %s %s\n' "$CAPTURE_SCRIPT" "${capture_args[*]}"
                first_capture=0
            elif "$CAPTURE_SCRIPT" "${capture_args[@]}" >"$capture_log" 2>&1; then
                first_capture=0
                if [[ ! -f "$dataset" ]]; then
                    printf '      capture reported success but %s is missing\n' \
                        "$dataset" >&2
                    status="missing"
                fi
            else
                printf '      capture failed, see %s\n' "$capture_log" >&2
                tail -5 "$capture_log" | sed 's/^/      | /' >&2 || true
                status="capture-failed"
            fi
        fi
    fi

    if (( DRY_RUN )); then
        printf '+ %s --dataset %s --calibration %s --columns %s --rows %s ' \
            "$CHECK_BIN" "$dataset" "$CALIBRATION" "$COLUMNS" "$ROWS"
        printf -- '--square-mm %s --summary\n' "$SQUARE_MM"
        continue
    fi

    frame=""; field=""; corners=""; board=""; p95=""; margin=""
    lverdict=""; mapping=""; hand=""; dir=""; rp95=""; rmargin=""; rverdict=""
    shape=""; lattice_cols=""; lattice_rows=""

    if [[ -z "$status" ]]; then
        set +e
        "$CHECK_BIN" --dataset "$dataset" --calibration "$CALIBRATION" \
            --columns "$COLUMNS" --rows "$ROWS" --square-mm "$SQUARE_MM" \
            --summary 2>&1 | tee "$check_log"
        code=${PIPESTATUS[0]}
        set -e

        case "$code" in
            0) status="pass" ;;
            3) status="inconclusive" ;;
            1) status="fail" ;;
            *) status="error" ;;
        esac

        frame="$(summary_value "$check_log" frame)"
        field="$(summary_value "$check_log" field_deg)"
        corners="$(summary_value "$check_log" left_corners)"
        board="$(summary_value "$check_log" board_corners)"
        p95="$(summary_value "$check_log" distortion_p95_px)"
        margin="$(summary_value "$check_log" distortion_margin_x)"
        lverdict="$(summary_value "$check_log" distortion_verdict)"
        mapping="$(summary_value "$check_log" distortion_mapping)"
        shape="$(summary_value "$check_log" board_shape_ok)"
        lattice_cols="$(summary_value "$check_log" lattice_columns)"
        lattice_rows="$(summary_value "$check_log" lattice_rows)"
        hand="$(summary_value "$check_log" extrinsic_handedness)"
        dir="$(summary_value "$check_log" extrinsic_direction)"
        rp95="$(summary_value "$check_log" extrinsic_p95_px)"
        rmargin="$(summary_value "$check_log" extrinsic_margin_x)"
        rverdict="$(summary_value "$check_log" extrinsic_verdict)"

        if [[ -z "$lverdict" ]]; then
            status="error"
            printf '      no summary block; the checker stopped early\n' >&2
        elif [[ "$shape" == "0" ]]; then
            # A wrong --board still fits a sub-block perfectly, so every later
            # placement would waste another capture. Stop while it is cheap.
            printf '\n画面里长出来的晶格是 %sx%s，声明的是 %sx%s 内角点。\n' \
                "$lattice_cols" "$lattice_rows" "$COLUMNS" "$ROWS" >&2
            printf '整个会话停下：--board 指的是内角点数，不是格子数。\n' >&2
            exit 2
        fi
    fi

    R_POS+=("$placement"); R_STATUS+=("$status")
    R_FRAME+=("$frame"); R_FIELD+=("$field"); R_CORNERS+=("$corners")
    R_BOARD+=("$board"); R_P95+=("$p95"); R_MARGIN+=("$margin")
    R_VERDICT+=("$lverdict"); R_MAPPING+=("$mapping")
    R_HAND+=("$hand"); R_DIR+=("$dir")
    R_RP95+=("$rp95"); R_RMARGIN+=("$rmargin"); R_RVERDICT+=("$rverdict")
    R_DATASET+=("$dataset")

    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' \
        "$placement" "$status" "$frame" "$field" "$corners" "$board" "$p95" "$margin" \
        "$lverdict" "$mapping" "$hand" "$dir" "$rp95" "$rmargin" "$rverdict" \
        "$dataset" >> "$TSV"

    if [[ "$status" == "fail" ]] && (( FAIL_FAST )); then
        printf '\nstopping: --fail-fast\n' >&2
        break
    fi
done

if (( DRY_RUN )); then
    printf '\ndry run: nothing was captured or checked\n'
    exit 0
fi

# --- aggregate -------------------------------------------------------------
# Plain indexed arrays and awk: macOS still ships bash 3.2, which has no
# namerefs and no associative arrays.
data_count=0
pass_count=0
fail_count=0
missing_count=0
for status in "${R_STATUS[@]}"; do
    case "$status" in
        pass)         data_count=$((data_count + 1)); pass_count=$((pass_count + 1)) ;;
        inconclusive) data_count=$((data_count + 1)) ;;
        fail)         data_count=$((data_count + 1)); fail_count=$((fail_count + 1)) ;;
        *)            missing_count=$((missing_count + 1)) ;;
    esac
done

unique_of() {
    # $@: values; prints the distinct non-empty ones, one per line, sorted.
    printf '%s\n' "$@" | awk 'NF' | sort -u
}

mapping_list="$(unique_of "${R_MAPPING[@]}")"
extrinsic_list="$(
    for i in "${!R_POS[@]}"; do
        if [[ -n "${R_HAND[$i]}" ]]; then
            printf '%s/%s\n' "${R_HAND[$i]}" "${R_DIR[$i]}"
        fi
    done | sort -u
)"

mapping_disagree=0
extrinsic_disagree=0
[[ "$(printf '%s\n' "$mapping_list" | awk 'NF' | wc -l | tr -d ' ')" -gt 1 ]] && mapping_disagree=1
[[ "$(printf '%s\n' "$extrinsic_list" | awk 'NF' | wc -l | tr -d ' ')" -gt 1 ]] && extrinsic_disagree=1

printf '\n== session summary ==\n'
{
    printf 'placement\tfield\tcorners\tdist p95\tx\tdistortion\textr\tp95\tx\tverdict\n'
    for i in "${!R_POS[@]}"; do
        case "${R_STATUS[$i]}" in
            pass|inconclusive|fail)
                short_hand="-"
                case "${R_HAND[$i]}" in
                    as_recorded) short_hand="orig" ;;
                    flip_yz)     short_hand="flip" ;;
                esac
                short_dir="-"
                case "${R_DIR[$i]}" in
                    left_to_right) short_dir="L>R" ;;
                    right_to_left) short_dir="R>L" ;;
                esac
                printf '%s\t%.1f\t%s/%s\t%s\t%s\t%s\t%s/%s\t%s\t%s\t%s\n' \
                    "${R_POS[$i]}" "${R_FIELD[$i]:-0}" \
                    "${R_CORNERS[$i]:-0}" "${R_BOARD[$i]:-0}" \
                    "${R_P95[$i]:-0}" \
                    "$(awk -v m="${R_MARGIN[$i]:--1}" \
                        'BEGIN { if (m < 0) print "-"; else if (m > 99) printf ">99x"; else printf "%.1fx", m }')" \
                    "${R_VERDICT[$i]}" "$short_hand" "$short_dir" \
                    "${R_RP95[$i]:--1}" \
                    "$(awk -v m="${R_RMARGIN[$i]:--1}" \
                        'BEGIN { if (m < 0) print "-"; else if (m > 99) printf ">99x"; else printf "%.1fx", m }')" \
                    "${R_RVERDICT[$i]}"
                ;;
            *)
                printf '%s\t-\t-\t-\t-\t%s\t-\t-\t-\t-\n' \
                    "${R_POS[$i]}" "${R_STATUS[$i]}"
                ;;
        esac
    done
} | column -t -s "$(printf '\t')"

verdict=""
reason=""
if (( data_count == 0 )); then
    verdict="NO DATA"
    reason="所有位置都没有可用的测量结果，先看 logs/ 里的采集日志"
elif (( fail_count > 0 )); then
    verdict="FAIL"
    reason="$fail_count 个位置的重投影超过 2 px"
elif (( mapping_disagree )); then
    verdict="FAIL"
    reason="不同位置选出了不同的系数映射（$(printf '%s' "$mapping_list" | tr '\n' ' ')），至少有一个视角是巧合"
elif (( extrinsic_disagree )); then
    verdict="FAIL"
    reason="不同位置选出了不同的外参约定（$(printf '%s' "$extrinsic_list" | tr '\n' ' ')）"
elif (( pass_count >= MIN_DISCRIMINATIVE )); then
    verdict="PASS"
    reason="$data_count 个位置自洽，其中 $pass_count 个把两套假设拉开了 3 倍以上"
else
    verdict="INCONCLUSIVE"
    reason="$data_count 个位置都自洽，但只有 $pass_count 个拉开了 3 倍差距（需要 $MIN_DISCRIMINATIVE 个）"
fi

if (( missing_count > 0 )) && (( data_count > 0 )); then
    reason="${reason}；另有 ${missing_count} 个位置没有数据"
fi

# The checker emits tokens; the report is read by a human.
mapping_label() {
    case "$1" in
        shader_k0k1k3k4)   printf 'shader k0 k1 k3 k4（raw[0],[1],[3],[4]）' ;;
        ablation_k0k1k2k3) printf 'ablation k0 k1 k2 k3（raw[0..3]）' ;;
        *)                 printf '%s' "$1" ;;
    esac
}

extrinsic_label() {
    case "$1" in
        flip_yz/left_to_right)  printf 'flip yz + 左->右（R\x27 = F R F^T, t\x27 = F t）' ;;
        as_recorded/left_to_right) printf '原样 + 左->右' ;;
        flip_yz/right_to_left)  printf 'flip yz + 右->左' ;;
        as_recorded/right_to_left) printf '原样 + 右->左' ;;
        *)                      printf '%s' "$1" ;;
    esac
}

printf '\n== session verdict ==\n'
if [[ -n "$mapping_list" && "$mapping_disagree" -eq 0 ]]; then
    printf 'distortion   %s   (%d 个位置一致)\n' \
        "$(mapping_label "$mapping_list")" "$data_count"
fi
if [[ -n "$extrinsic_list" && "$extrinsic_disagree" -eq 0 ]]; then
    printf 'extrinsics   %s\n' "$(extrinsic_label "$extrinsic_list")"
fi
if (( mapping_disagree )); then
    printf 'distortion   %s\n' "$(printf '%s' "$mapping_list" | tr '\n' ' ')"
fi
if (( extrinsic_disagree )); then
    printf 'extrinsics   %s\n' "$(printf '%s' "$extrinsic_list" | tr '\n' ' ')"
fi
printf 'session      %s   %s\n' "$verdict" "$reason"

case "$verdict" in
    PASS)
        cat <<'EOF'

拍板：两件事都定下来了，而且不止一个视角支持它。
  distortion  raw[0], raw[1], raw[3], raw[4] -> k1..k4（shader 的映射）
  extrinsics  R' = F R F^T, t' = F t，F = diag(1, -1, -1)，左->右
EOF
        ;;
    INCONCLUSIVE)
        cat <<'EOF'

没有一个位置和标定相矛盾，但这次也没把两套假设分开。把板子再往画面边缘推，
让最外角点超过 50°，重拍一次。只拍中间那个位置永远是这个结论。
EOF
        ;;
    FAIL)
        cat <<EOF

先别拿这个结论去改标定文件。按顺序排除：
  1. logs/ 里对应位置的采集日志，看是不是 capture 就失败了
  2. 上报的 board 形状是否真的是内角点 ${COLUMNS}x${ROWS}
  3. 板子是否平整、是否有高光（看 used 是否明显小于 corners）
  4. 两只眼是否都完整看到了整块板
以上都排除之后，才轮到怀疑 calibration.bin。
EOF
        ;;
esac

# --- report ----------------------------------------------------------------
{
    printf '# 棋盘校验会话 %s\n\n' "$(basename "$SESSION")"
    printf -- '- 板子：%sx%s 内角点，%s mm 方格\n' "$COLUMNS" "$ROWS" "$SQUARE_MM"
    printf -- '- 位置：%s\n' "${PLACEMENTS[*]}"
    printf -- '- 标定：`%s`\n\n' "$CALIBRATION"
    printf '| 位置 | 最外角点 | 角点 | 畸变 P95 | 差距 | 畸变判定 | 外参 | P95 | 差距 | 外参判定 |\n'
    printf '| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |\n'
    for i in "${!R_POS[@]}"; do
        case "${R_STATUS[$i]}" in
            pass|inconclusive|fail)
                printf '| %s | %s° | %s/%s | %s px | %s | %s | `%s/%s` | %s px | %s | %s |\n' \
                    "${R_POS[$i]}" "${R_FIELD[$i]:-0}" "${R_CORNERS[$i]:-0}" \
                    "${R_BOARD[$i]:-0}" "${R_P95[$i]:-0}" \
                    "$(awk -v m="${R_MARGIN[$i]:--1}" \
                        'BEGIN { if (m < 0) print "-"; else if (m > 99) printf ">99x"; else printf "%.1fx", m }')" \
                    "${R_VERDICT[$i]}" "${R_HAND[$i]}" "${R_DIR[$i]}" \
                    "${R_RP95[$i]:--1}" \
                    "$(awk -v m="${R_RMARGIN[$i]:--1}" \
                        'BEGIN { if (m < 0) print "-"; else if (m > 99) printf ">99x"; else printf "%.1fx", m }')" \
                    "${R_RVERDICT[$i]}"
                ;;
            *)
                printf '| %s | - | - | - | - | %s | - | - | - | - |\n' \
                    "${R_POS[$i]}" "${R_STATUS[$i]}"
                ;;
        esac
    done
    printf '\n## %s\n\n%s\n' "$verdict" "$reason"
    if [[ -n "$mapping_list" && "$mapping_disagree" -eq 0 ]]; then
        printf '\n- 畸变映射：`%s`\n' "$mapping_list"
    fi
    if [[ -n "$extrinsic_list" && "$extrinsic_disagree" -eq 0 ]]; then
        printf -- '- 外参约定：`%s`\n' "$extrinsic_list"
    fi
    printf '\n逐位置校验输出：`%s/`\n' "$LOGS"
    printf '原始数字：`%s`\n' "$TSV"
} > "$REPORT"

printf '\nreport       %s\n' "$REPORT"
printf 'logs         %s/\n' "$LOGS"
printf 'datasets     %s/\n' "$CAPTURES"

case "$verdict" in
    PASS)         exit 0 ;;
    INCONCLUSIVE) exit 3 ;;
    "NO DATA")    exit 4 ;;
    *)            exit 1 ;;
esac
