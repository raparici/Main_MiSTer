#!/bin/bash
# Copyright © 2026 Ruben Aparicio (@raparici)
# SPDX-License-Identifier: GPL-3.0-or-later
#
# BigMig installer and update client (run by the OSD's Check Updates).

set -u
set -o pipefail

UPDATER_VERSION="1.2.1"
UPDATER_PROTO=1

FAT="${BIGMIG_FAT:-/media/fat}"
RESULT="${BIGMIG_RESULT:-/tmp/bigmig_update.result}"
WORK="${BIGMIG_WORK:-$FAT/.bigmig_update}"
BACKUPS="${BIGMIG_BACKUPS:-$FAT/.bigmig_backup}"
STAMP="${BIGMIG_STAMP:-$FAT/config/bigmig.version}"
CHANNEL_DEFAULT="stable"
BASE_URL="${BIGMIG_BASE_URL:-https://raw.githubusercontent.com/raparici/BigMig-Emu68A9/main/updates}"
MANIFEST_FILE="${BIGMIG_MANIFEST_FILE:-}"
CURL_OPTS="${BIGMIG_CURL_OPTS:--fsSL --connect-timeout 15 --max-time 300}"
BACKUP_KEEP=2
GUEST_ROOT="$FAT/games/Amiga"
TXT_ANSWER="${BIGMIG_TXT_REPLACE:-}"
TXT_TIMEOUT="${BIGMIG_TXT_TIMEOUT:-60}"   # seconds the console question waits; then: keep yours
INI_ANSWER="${BIGMIG_INI_REPLACE:-}"
FRESH_CORE_DIR="$FAT/_Computer"
SCRIPT_HOME="$FAT/Scripts/bigmig_update.sh"
SELF_INSTALL="${BIGMIG_SELF_INSTALL:-1}"
SELF_PATH="$0"
ALLOW_FRESH=0; ALLOW_MULTI=0; FRESH_CORE=0; RBF_EXTRA=""
CONSOLE=0; MANIFEST_LOADED=0
MENU_NOTTY="${BIGMIG_MENU_NOTTY:-0}"; AUTO=0

SCHEMA_MAX=2
ROLES_OK=" main core firmware guest "

TMP=""; LOCK_OWNED=0; LOCK_DIR="$FAT/.bigmig_update.lock"
cleanup() { [ -n "$TMP" ] && rm -rf "$TMP"; [ "$LOCK_OWNED" = 1 ] && rm -rf "$LOCK_DIR"; }
trap cleanup EXIT

say()  { printf '%s\n' "$*"; }
warn() { printf '⚠ %s\n' "$*" >&2; }

STATUS="error"; REASON="not run"; INSTALLED=""; LATEST=""; CODE=2; CHANGES=""
result_write() {
	local d; d=$(dirname "$RESULT"); [ -d "$d" ] || mkdir -p "$d" 2>/dev/null
	{
		printf 'proto=%s\n'          "$UPDATER_PROTO"
		printf 'updater=%s\n'        "$UPDATER_VERSION"
		printf 'status=%s\n'         "$STATUS"
		printf 'installed_tag=%s\n'  "$INSTALLED"
		printf 'latest_tag=%s\n'     "$LATEST"
		printf 'channel=%s\n'        "${CHANNEL:-$CHANNEL_DEFAULT}"
		printf 'reason=%s\n'         "$REASON"
		printf 'changes=%s\n'        "$CHANGES"
	} > "$RESULT.part" 2>/dev/null && mv -f "$RESULT.part" "$RESULT" 2>/dev/null
}
die() { STATUS="error"; REASON="$1"; CODE=2; result_write; printf '⛔ %s\n' "$1" >&2
	[ "$CONSOLE" = 1 ] && printf 'BigMig: FAILED - %s\n' "$1"; exit 2; }

# ══ 0 . preflight ════════════════════════════════════════════════════════════════════════════
need_tool() { command -v "$1" >/dev/null 2>&1 || die "$1 not found on this card"; }

preflight() {
	need_tool curl
	need_tool sha256sum
	need_tool awk
	local y; y=$(date +%Y 2>/dev/null || echo 1970)
	if [ $((10#$y)) -lt 2000 ] && [ "$CONSOLE" = 1 ]; then
		say "waiting for the network clock (NTP)..."
		local i=0
		while [ $i -lt 30 ] && [ $((10#$y)) -lt 2000 ]; do
			sleep 2; i=$((i+1)); y=$(date +%Y 2>/dev/null || echo 1970)
		done
	fi
	[ $((10#$y)) -ge 2000 ] || die "clock not set (no NTP yet)"
	[ -r /etc/ssl/certs/cacert.pem ] && export SSL_CERT_FILE=/etc/ssl/certs/cacert.pem
	[ -d "$FAT" ] || die "card root $FAT not found"
	# a typo in an answer must be loud and EARLY (before anything is downloaded), never read as a no
	case "$TXT_ANSWER" in ''|yes|no) : ;; *) die "BIGMIG_TXT_REPLACE must be yes or no" ;; esac
	case "$INI_ANSWER" in ''|yes|no) : ;; *) die "BIGMIG_INI_REPLACE must be yes or no" ;; esac
	case "$TXT_TIMEOUT" in ''|*[!0-9]*) die "BIGMIG_TXT_TIMEOUT must be seconds" ;; esac
}

FLATTEN_PY='
import json, sys, re
ALLOWED_TOP  = {"schema","channel","generated","release","set","artifacts","known_hashes","signature"}
ALLOWED_REL  = {"tag","notes","min_updater"}
ALLOWED_ART  = {"role","file","install","sha256","size","url","version","running_binary",
                "requires","sidecar","supersedes_glob"}
ALLOWED_SIDE = {"file","sha256","size","url","overwrite"}
ALLOWED_KH   = {"role","tags","version"}
KH_ROLES     = {"main","core","firmware","sidecar","guest"}
HEX64 = re.compile(r"^[0-9a-f]{64}$")
def bad(m):
    sys.stderr.write("manifest: %s\n" % m); sys.exit(3)
def emit(k, v):
    if isinstance(v, bool): v = "true" if v else "false"
    v = str(v)
    if "\t" in v or "\n" in v: bad("value of %s contains a tab or newline" % k)
    sys.stdout.write("%s\t%s\n" % (k, v))
try:
    d = json.load(open(sys.argv[1], "rb"))
except Exception as e:
    bad("not valid JSON (%s)" % type(e).__name__)
if not isinstance(d, dict): bad("top level is not an object")
extra = set(d) - ALLOWED_TOP
if extra: bad("unknown top-level key(s): %s" % ",".join(sorted(extra)))
for k in ("schema","channel","release","set","artifacts"):
    if k not in d: bad("missing top-level key: %s" % k)
emit("schema", d["schema"]); emit("channel", d["channel"])
emit("generated", d.get("generated",""))
rel = d["release"]
if not isinstance(rel, dict): bad("release is not an object")
extra = set(rel) - ALLOWED_REL
if extra: bad("unknown release key(s): %s" % ",".join(sorted(extra)))
for k in sorted(rel): emit("release."+k, rel[k])
st = d["set"]
if not isinstance(st, list) or not st: bad("set must be a non-empty list")
emit("set", " ".join(str(x) for x in st))
arts = d["artifacts"]
if not isinstance(arts, dict) or not arts: bad("artifacts must be a non-empty object")
for name in sorted(arts):
    if not re.match(r"^[a-z][a-z0-9_]{0,15}$", name): bad("bad artifact name %r" % name)
    a = arts[name]
    if not isinstance(a, dict): bad("artifact %s is not an object" % name)
    extra = set(a) - ALLOWED_ART
    if extra: bad("artifact %s: unknown key(s): %s" % (name, ",".join(sorted(extra))))
    for k in ("role","file","install","sha256","size","url"):
        if k not in a: bad("artifact %s: missing %s" % (name, k))
    if not HEX64.match(str(a["sha256"]).lower()): bad("artifact %s: sha256 is not 64 hex" % name)
    if not isinstance(a["size"], int) or a["size"] <= 0: bad("artifact %s: size" % name)
    for k in sorted(a):
        if k == "requires":
            r = a[k]
            if not isinstance(r, dict): bad("artifact %s: requires is not an object" % name)
            for rk in sorted(r): emit("artifact.%s.requires.%s" % (name, rk), r[rk])
        elif k == "sidecar":
            s = a[k]
            if not isinstance(s, dict): bad("artifact %s: sidecar is not an object" % name)
            extra = set(s) - ALLOWED_SIDE
            if extra: bad("artifact %s sidecar: unknown key(s): %s" % (name, ",".join(sorted(extra))))
            for sk in ("file","sha256","size","url"):
                if sk not in s: bad("artifact %s sidecar: missing %s" % (name, sk))
            if not HEX64.match(str(s["sha256"]).lower()): bad("artifact %s sidecar: sha256" % name)
            for sk in sorted(s): emit("artifact.%s.sidecar.%s" % (name, sk), s[sk])
        else:
            emit("artifact.%s.%s" % (name, k), a[k])
kh = d.get("known_hashes", {})
if not isinstance(kh, dict): bad("known_hashes is not an object")
for h in sorted(kh):
    if not HEX64.match(str(h).lower()): bad("known_hashes: %r is not 64 hex" % h)
    e = kh[h]
    if not isinstance(e, dict): bad("known_hashes[%s] is not an object" % h)
    extra = set(e) - ALLOWED_KH
    if extra: bad("known_hashes[%s]: unknown key(s): %s" % (h, ",".join(sorted(extra))))
    if "tags" not in e: bad("known_hashes[%s]: missing tags" % h)
    if "role" in e and e["role"] not in KH_ROLES:
        bad("known_hashes[%s]: unknown role %r" % (h, e["role"]))
    if not isinstance(e["tags"], list) or not e["tags"]:
        bad("known_hashes[%s]: tags must be a non-empty list" % h)
    for t in e["tags"]:
        if not re.match(r"^[A-Za-z0-9._-]{1,23}$", str(t)):
            bad("known_hashes[%s]: bad tag %r" % (h, t))
    emit("known.%s.tags" % h.lower(), " ".join(str(t) for t in e["tags"]))
    for k in sorted(e):
        if k != "tags": emit("known.%s.%s" % (h.lower(), k), e[k])
sig = d.get("signature")
if sig is not None:
    if not isinstance(sig, dict): bad("signature is not an object")
    for k in sorted(sig): emit("signature."+k, sig[k])
'

FLAT=""
mf()  { awk -F'\t' -v k="$1" '$1==k{print $2; f=1; exit} END{ if(!f) exit 1 }' "$FLAT"; }
mfd() { mf "$1" 2>/dev/null || printf '%s' "${2-}"; }     # with a default
mfk() { awk -F'\t' -v p="$1" 'index($1,p)==1{print substr($1,length(p)+1)}' "$FLAT"; }

manifest_load() {
	CHANNEL="$1"
	TMP=$(mktemp -d "${TMPDIR:-/tmp}/bigmig_upd.XXXXXX") || die "cannot make a temp dir"
	local raw="$TMP/manifest.json"
	if [ -n "$MANIFEST_FILE" ]; then
		cp "$MANIFEST_FILE" "$raw" || die "cannot read $MANIFEST_FILE"
	else
		need_tool curl
		local tries=0
		# shellcheck disable=SC2086
		until curl $CURL_OPTS -o "$raw" "$BASE_URL/$CHANNEL.json"; do
			tries=$((tries+1))
			{ [ "$CONSOLE" = 1 ] && [ "$tries" -le 12 ]; } || die "cannot reach the update server"
			[ "$tries" = 1 ] && say "waiting for the network (the update server is not reachable yet)..."
			sleep 5
		done
	fi
	[ -s "$raw" ] || die "the manifest came back empty"
	command -v python3 >/dev/null 2>&1 || die "python3 not found on this card"
	FLAT="$TMP/manifest.flat"
	python3 -c "$FLATTEN_PY" "$raw" > "$FLAT" || die "the manifest is malformed"
	[ -s "$FLAT" ] || die "the manifest is malformed"
	manifest_validate
}

# ── the SCHEMA REFUSALS.  Each one exists so a class of accident cannot be published.
manifest_validate() {
	local sch; sch=$(mf schema) || die "manifest has no schema"
	case "$sch" in
		''|*[!0-9]*) die "manifest schema is not a number" ;;
	esac
	[ "$sch" -le "$SCHEMA_MAX" ] || die "manifest is newer than me"
	local ch; ch=$(mf channel) || die "manifest has no channel"
	[ "$ch" = "$CHANNEL" ] || die "manifest is for channel $ch"
	local minu; minu=$(mfd release.min_updater 1)
	case "$minu" in ''|*[!0-9]*) die "bad release.min_updater" ;; esac
	[ "$UPDATER_PROTO" -ge "$minu" ] || die "this updater is too old"
	local tag; tag=$(mf release.tag) || die "manifest has no release tag"
	case "$tag" in
		''|*..*|*[!ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-]*)
			die "bad release tag in the manifest" ;;
	esac

	local name role inst nguest=0
	for name in $(mfk "artifact." | sed -n 's/^\([a-z0-9_]*\)\..*$/\1/p' | sort -u); do
		role=$(mf "artifact.$name.role") || die "artifact $name has no role"
		case "$ROLES_OK" in
			*" $role "*) : ;;
			*) die "illegal role '$role' in manifest" ;;
		esac
		if [ "$role" = guest ]; then
			[ "$sch" -ge 2 ] || die "guest HDF needs schema 2"
			nguest=$((nguest+1))
			guest_validate "$name"
		fi
		inst=$(mf "artifact.$name.install")
		dest_validate "$role" "$inst" || exit 2
		case "$(mfd "artifact.$name.url" "")" in https://?*) : ;; *) die "artifact $name: url is not https://" ;; esac
		if mf "artifact.$name.sidecar.url" >/dev/null 2>&1; then
			case "$(mf "artifact.$name.sidecar.url")" in https://?*) : ;; *) die "artifact $name: .txt url is not https://" ;; esac
		fi
		local glob
		glob=$(mfd "artifact.$name.supersedes_glob" "")
		if [ -n "$glob" ]; then
			case "$glob" in
				'BigMig*.rbf'|'BigMig*.txt') : ;;
				*) die "unanchored glob '$glob'" ;;
			esac
		fi
	done
	[ "$nguest" -le 1 ] || die "more than one guest HDF"
}

guest_validate() {
	local f; f=$(mf "artifact.$1.file")
	guest_name_ok "$f" || die "bad guest HDF name '$f'"
	[ -z "$(mfk "artifact.$1.requires.")" ] || die "the guest HDF takes no requires"
	[ -z "$(mfk "artifact.$1.sidecar.")" ]  || die "the guest HDF takes no sidecar"
	mf "artifact.$1.running_binary" >/dev/null 2>&1 && die "the guest HDF is not a binary"
	mf "artifact.$1.supersedes_glob" >/dev/null 2>&1 && die "the guest HDF supersedes nothing"
	return 0
}
guest_name_ok() {   # BigMig_Guest_<something>.hdf, from [A-Za-z0-9._-] only, no "..", no "/"
	case "$1" in
		BigMig_Guest_?*.hdf) : ;;
		*) return 1 ;;
	esac
	case "$1" in
		*/*|*..*|*[!ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-]*) return 1 ;;
	esac
	return 0
}

CARD_ROOT="/media/fat"
fat_rebase() {
	case "$1" in
		"$CARD_ROOT"/*) printf '%s%s' "$FAT" "${1#$CARD_ROOT}" ;;
		*)              printf '%s' "$1" ;;
	esac
}

# ── dest_validate - the MANIFEST-time half of rule 1/2.  A manifest may not even ASK.
dest_validate() {
	local role="$1" path="$2" base
	case "$path" in
		discover:bigmig_rbf) [ "$role" = core ] || die "discover: only for the core"; return 0 ;;
		discover:bigmig_guest_hdf)
			[ "$role" = guest ] || die "discover: guest HDF only"; return 0 ;;
	esac
	[ "$role" = guest ] && die "the guest HDF is placed by discovery only"
	case "$path" in
		*..*|*'*'*|*'?'*|*'['*) die "install path has a wildcard" ;;
	esac
	case "$path" in
		"$CARD_ROOT"/*) : ;;
		*) die "install path is not under $CARD_ROOT" ;;
	esac
	base=$(basename "$path")
	dest_allow "$(fat_rebase "$path")" "$base" || return 1
	return 0
}

dest_allow() {
	local path="$1" base="${2:-}"
	[ -n "$base" ] || base=$(basename "$path")
	case "$base" in
		MiSTer)
			die "REFUSED: never write the generic Main (MiSTer)" ;;
		Emu68.img)
			# rule 2: inside linux/, Emu68.img and nothing else.
			case "$path" in
				*/linux/Emu68.img) return 0 ;;
				*) die "Emu68.img only under linux/" ;;
			esac ;;
	esac
	case "$path" in
		*/linux/*) die "REFUSED: linux/ holds only Emu68.img" ;;
	esac
	case "$base" in
		MiSTer_BigMig)   return 0 ;;
		BigMig_Guest_*.hdf)
			guest_name_ok "$base" || die "REFUSED: '$base' is not a guest HDF name"
			local rel="${path#"$GUEST_ROOT"/}"
			[ "$rel" != "$path" ] || die "REFUSED: a guest HDF goes under games/Amiga only"
			case "$rel" in
				*/*/*) die "REFUSED: a guest HDF goes at most one folder below games/Amiga" ;;
			esac
			case "/$rel" in
				*/../*|*/./*) die "REFUSED: a guest HDF path may not climb" ;;
			esac
			return 0 ;;
		BigMig*.rbf|BigMig*.txt) return 0 ;;
	esac
	die "REFUSED: '$base' is not ours to write"
}

ver_ge() {   # ver_ge <have> <want>  -> 0 when have >= want
	awk -v a="$1" -v b="$2" 'BEGIN{
		na=split(a,x,"."); nb=split(b,y,".");
		n = (na>nb)?na:nb;
		for (i=1;i<=n;i++) {
			ai = (i<=na)?x[i]+0:0; bi = (i<=nb)?y[i]+0:0;
			if (ai>bi) exit 0; if (ai<bi) exit 1;
		}
		exit 0 }'
}
req_satisfied() {
	local have="$1" expr="$2"
	case "$expr" in
		'>='*) ver_ge "$have" "${expr#>=}" ;;
		*) die "unsupported requires '$expr'" ;;
	esac
}

RBF_PATH=""
cores_found() {
	local d f
	for d in "$FAT" "$FAT/_Computer"; do
		[ -d "$d" ] || continue
		for f in "$d"/BigMig*.rbf; do
			[ -f "$f" ] && printf '%s\n' "$f"
		done
	done
	return 0
}
core_fresh_name() {   # core_fresh_name <core artifact>
	local f; f=$(mf "artifact.$1.file") || return 1
	case "$f" in BigMig?*.rbf) : ;; *) return 1 ;; esac
	case "$f" in
		*/*|*..*|*[!ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-]*) return 1 ;;
	esac
	printf '%s' "$f"
}
cores_elsewhere() {
	local f k known
	known=$( { printf '%s\n' "$RBF_PATH"; printf '%s\n' "$RBF_EXTRA"; } | grep . || true)
	shopt -s nocaseglob
	for f in "$FAT"/bigmig*.rbf "$FAT"/_*/bigmig*.rbf "$FAT"/_*/*/bigmig*.rbf \
	         "$GUEST_ROOT"/bigmig*.rbf "$GUEST_ROOT"/*/bigmig*.rbf; do
		[ -f "$f" ] || continue
		local same=0
		while IFS= read -r k; do [ -n "$k" ] && [ "$f" -ef "$k" ] && same=1; done <<EOF
$known
EOF
		[ "$same" = 1 ] || printf '%s\n' "$f"
	done
	shopt -u nocaseglob
	return 0
}
discover_rbf() {   # discover_rbf [core artifact]
	local all n f
	all=$(cores_found)
	n=$(printf '%s' "$all" | grep -c . || true)
	if [ "$n" -eq 0 ]; then
		# 1.2.0 . a FIRST install, when the mode allows it (--install and the console; never --check).
		[ "$ALLOW_FRESH" = 1 ] || die "no BigMig*.rbf on the card"
		local else_; else_=$(cores_elsewhere)
		if [ -n "$else_" ]; then
			warn "a BigMig core is already on this card, in a place this updater does not use:"
			printf '%s\n' "$else_" | while IFS= read -r f; do warn "    $f"; done
			warn "move it to /media/fat/_Computer/ (or delete it), then run this again"
			die "a BigMig core is in another folder"
		fi
		local fn; fn=$(core_fresh_name "${1:-}") || die "bad core file name in the manifest"
		RBF_PATH="$FRESH_CORE_DIR/$fn"; FRESH_CORE=1; RBF_EXTRA=""
		return 0
	fi
	if [ "$n" -gt 1 ]; then
		warn "more than one BigMig core is installed:"
		while IFS= read -r f; do [ -n "$f" ] && warn "    $f"; done <<EOF
$all
EOF
		[ "$ALLOW_MULTI" = 1 ] || die "two BigMig cores: remove one first"
		RBF_EXTRA=$(printf '%s\n' "$all" | sed '1d')
	fi
	RBF_PATH=$(printf '%s\n' "$all" | sed -n '1p')
}

sha_of() { [ -f "$1" ] || return 1; sha256sum "$1" | awk '{print $1}'; }

resolve_paths() {
	local name inst
	for name in $(mfk "artifact." | sed -n 's/^\([a-z0-9_]*\)\..*$/\1/p' | sort -u); do
		inst=$(mfd "artifact.$name.install" "")
		[ "$inst" = "discover:bigmig_rbf" ] || continue
		CORE_ART="$name"
		discover_rbf "$name"       # dies HERE, in the main shell, where `exit` means exit
		return 0
	done
	return 0
}

# resolve an artifact's installed destination.  Prints the path; NEVER dies (see resolve_paths).
dest_of() {
	local name="$1" inst
	inst=$(mf "artifact.$name.install") || return 1
	if [ "$inst" = "discover:bigmig_rbf" ]; then
		[ -n "$RBF_PATH" ] || return 1
		printf '%s' "$RBF_PATH"          # already a real path: discover_rbf searched $FAT
	elif [ "$inst" = "discover:bigmig_guest_hdf" ]; then
		[ -n "$GUEST_PATH" ] || return 1
		printf '%s' "$GUEST_PATH"
	else
		fat_rebase "$inst"               # identity in production; see fat_rebase()
	fi
}

machine_members() {
	local name out=""
	for name in $(mf set); do
		case "$(mfd "artifact.$name.role" "")" in
			main|core|firmware) out="$out$name " ;;
		esac
	done
	printf '%s' "${out% }"
}

GUEST_NAME=""; GUEST_FILE=""; GUEST_PATH=""; GUEST_STATE=""; GUEST_WANT=""
guest_candidates() {   # every BigMig_Guest_*.hdf at depth 1-2 under games/Amiga, one per line
	local f
	shopt -s nocaseglob
	for f in "$GUEST_ROOT"/BigMig_Guest_*.hdf "$GUEST_ROOT"/*/BigMig_Guest_*.hdf; do
		[ -f "$f" ] && printf '%s\n' "$f"
	done
	shopt -u nocaseglob
	return 0
}
guest_resolve() {
	GUEST_NAME=""; GUEST_FILE=""; GUEST_PATH=""; GUEST_STATE=""; GUEST_WANT=""
	local name
	for name in $(mf set); do
		[ "$(mfd "artifact.$name.role" "")" = guest ] && GUEST_NAME="$name"
	done
	[ -n "$GUEST_NAME" ] || return 0
	GUEST_FILE=$(mf "artifact.$GUEST_NAME.file")
	GUEST_WANT=$(mf "artifact.$GUEST_NAME.sha256" | tr 'A-Z' 'a-z')
	local want_lc f base same="" other="" list newest
	want_lc=$(printf '%s' "$GUEST_FILE" | tr 'A-Z' 'a-z')
	list=$(guest_candidates)
	while IFS= read -r f; do
		[ -n "$f" ] || continue
		base=$(basename "$f" | tr 'A-Z' 'a-z')
		[ "$base" = "$want_lc" ] || continue
		if [ "$(sha_of "$f")" = "$GUEST_WANT" ]; then [ -n "$same" ] || same="$f"
		else [ -n "$other" ] || other="$f"; fi
	done <<EOF
$list
EOF
	if [ -n "$same" ];  then GUEST_PATH="$same";  GUEST_STATE=same; return 0; fi
	if [ -n "$other" ]; then GUEST_PATH="$other"; GUEST_STATE=diff; return 0; fi
	# the newest BY NAME: "lowercased basename<TAB>path", byte order, last line
	newest=$(printf '%s\n' "$list" | awk -F/ 'NF { print tolower($NF) "\t" $0 }' \
		| LC_ALL=C sort | tail -1 | cut -f2-)
	if [ -n "$newest" ]; then GUEST_PATH="$(dirname "$newest")/$GUEST_FILE"
	else                      GUEST_PATH="$GUEST_ROOT/$GUEST_FILE"; fi
	[ -e "$GUEST_PATH" ] && die "$(basename "$GUEST_PATH") exists and is not a file"
	if [ "$(stamp_get guest.sha256 2>/dev/null)" = "$GUEST_WANT" ]; then GUEST_STATE=delivered
	else                                                                  GUEST_STATE=absent; fi
	return 0
}

TXT_PATH=""; TXT_STATE=""; TXT_HAVE=""; TXT_WANT=""; TXT_TAGS=""; TXT_ART=""
txt_classify() {
	TXT_PATH=""; TXT_STATE=""; TXT_HAVE=""; TXT_WANT=""; TXT_TAGS=""; TXT_ART=""
	local name
	for name in $PLAN_ROLES; do
		[ "$(mfd "artifact.$name.role" "")" = core ] || continue
		mf "artifact.$name.sidecar.sha256" >/dev/null 2>&1 && TXT_ART="$name"
	done
	[ -n "$TXT_ART" ] || return 0
	local core_dest; core_dest=$(dest_of "$TXT_ART") || { TXT_ART=""; return 0; }
	TXT_PATH="${core_dest%.rbf}.txt"                 # beside the core, same stem - as in 1.0.0
	TXT_WANT=$(mf "artifact.$TXT_ART.sidecar.sha256" | tr 'A-Z' 'a-z')
	if [ ! -e "$TXT_PATH" ]; then TXT_STATE=absent; return 0; fi
	[ -f "$TXT_PATH" ] || die "$(basename "$TXT_PATH") is not a file"
	TXT_HAVE=$(sha_of "$TXT_PATH")
	if [ "$TXT_HAVE" = "$TXT_WANT" ]; then TXT_STATE=current; return 0; fi
	if [ "$(mfd "known.$TXT_HAVE.role" "")" = sidecar ]; then
		TXT_STATE=ours; TXT_TAGS=$(mfd "known.$TXT_HAVE.tags" ""); return 0
	fi
	if [ "$(stamp_get txt.action 2>/dev/null)" = kept ] \
	   && [ "$(stamp_get txt.release 2>/dev/null)" = "$TXT_WANT" ]; then
		TXT_STATE=kept; return 0
	fi
	TXT_STATE=edited
	return 0
}

show_txt() {   # show_txt <label> <file>
	LC_ALL=C tr -cd '\11\12\40-\176' < "$2" | awk -v l="$1" '{ printf "        %-8s| %s\n", l, $0 }'
}

stamp_get() {   # stamp_get <key>
	[ -f "$STAMP" ] || return 1
	awk -F= -v k="$1" '$1==k{sub(/^[^=]*=/,""); print; f=1; exit} END{ if(!f) exit 1 }' "$STAMP"
}

INSTALLED_KIND=""
installed_resolve() {
	local roles; roles=$(machine_members)
	local name dest have want all_ok=1 tag=""
	if [ -f "$STAMP" ]; then
		tag=$(stamp_get tag || printf '')
		for name in $roles; do
			dest=$(dest_of "$name") || return 1
			have=$(sha_of "$dest" || printf '')
			want=$(stamp_get "sha256.$name" || printf '')
			if [ -z "$have" ] || [ -z "$want" ] || [ "$have" != "$want" ]; then all_ok=0; fi
		done
		if [ "$all_ok" = 1 ]; then INSTALLED="$tag"; INSTALLED_KIND="stamp-verified"; return 0; fi
		INSTALLED="$tag"; INSTALLED_KIND="changed"; return 0
	fi
	local cand="" first=1
	for name in $roles; do
		dest=$(dest_of "$name") || return 1
		have=$(sha_of "$dest" || printf '')
		[ -n "$have" ] || { cand=""; break; }
		local t; t=$(mfd "known.$(printf '%s' "$have" | tr 'A-Z' 'a-z').tags" "")
		[ -n "$t" ] || { cand=""; break; }
		if [ "$first" = 1 ]; then cand="$t"; first=0; else
			local keep="" x y
			for x in $cand; do
				for y in $t; do [ "$x" = "$y" ] && keep="$keep$x "; done
			done
			cand="${keep% }"
		fi
		[ -n "$cand" ] || break
	done
	if [ -n "$cand" ]; then
		INSTALLED=$(printf '%s\n' $cand | sort | tail -1)
		INSTALLED_KIND="adopted"; return 0
	fi
	INSTALLED=""; INSTALLED_KIND="unknown"; return 0
}

PLAN_ROLES=""
plan_build() {
	local roles; roles=$(mf set)
	local name
	for name in $roles; do
		mf "artifact.$name.role" >/dev/null 2>&1 || die "set names '$name' but it is missing"
	done
	local peer want have dest hsh
	for name in $roles; do
		for peer in $(mfk "artifact.$name.requires."); do
			want=$(mf "artifact.$name.requires.$peer")
			mf "artifact.$peer.role" >/dev/null 2>&1 \
				|| die "$name needs $peer, not in this release"
			# a pairing is between MACHINE files; the guest HDF is inert until a user runs Install
			[ "$(mfd "artifact.$peer.role" "")" = guest ] && die "$name cannot require the guest HDF"
			case " $roles " in
				*" $peer "*)
					have=$(mfd "artifact.$peer.version" "")
					[ -n "$have" ] || die "$peer has no version to check"
					req_satisfied "$have" "$want" \
						|| die "$name needs $peer $want, set has $have" ;;
				*)
					# the peer is not moving: the pairing has to hold against the INSTALLED one
					dest=$(dest_of "$peer") \
						|| die "$name needs $peer, not in the set"
					hsh=$(sha_of "$dest" 2>/dev/null || printf '')
					[ -n "$hsh" ] \
						|| die "$name needs $peer, which is absent"
					have=$(mfd "known.$(printf '%s' "$hsh" | tr 'A-Z' 'a-z').version" "")
					[ -n "$have" ] \
						|| die "cannot prove the $name/$peer pair"
					req_satisfied "$have" "$want" \
						|| die "$name needs $peer $want, card has $have" ;;
			esac
		done
	done
	local ordered="" mach
	mach=$(machine_members)
	for name in $mach; do [ "$(mfd "artifact.$name.role" "")" = firmware ] || ordered="$ordered$name "; done
	for name in $mach; do [ "$(mfd "artifact.$name.role" "")" = firmware ] && ordered="$ordered$name "; done
	PLAN_ROLES="${ordered% }"
}

CORE_ART=""; EXTRA_TXT_CHANGE=0; EXTRA_TXT_PLAN=""; TAB=$(printf '\t')
extra_txt_state() {   # extra_txt_state <txt path> -> absent | current | ours | kept | edited | notfile
	local p="$1" have
	[ -e "$p" ] || { printf 'absent'; return 0; }
	[ -f "$p" ] || { printf 'notfile'; return 0; }
	have=$(sha_of "$p")
	if [ "$have" = "$TXT_WANT" ]; then printf 'current'
	elif [ "$(mfd "known.$have.role" "")" = sidecar ]; then printf 'ours'
	# "keep mine" is remembered per .txt and per release .txt (review F5), like the main .txt's
	elif [ -n "$TXT_WANT" ] && [ "$(stamp_get "txtkept.$(txt_key "$p")" 2>/dev/null)" = "$TXT_WANT" ]; then printf 'kept'
	else printf 'edited'; fi
	return 0
}
txt_key() { printf '%s' "$1" | cksum | cut -d' ' -f1; }   # a stamp key for a .txt path
extras_current() {   # 0 = every other core already holds the release's core; sets EXTRA_TXT_CHANGE
	EXTRA_TXT_CHANGE=0
	[ -n "$RBF_EXTRA" ] || return 0
	local x want ok=0 st
	want=$(mf "artifact.$CORE_ART.sha256" | tr 'A-Z' 'a-z')
	while IFS= read -r x; do
		[ -n "$x" ] || continue
		[ "$(sha_of "$x" || printf '')" = "$want" ] || ok=1
		if [ -n "$TXT_ART" ]; then
			st=$(extra_txt_state "${x%.rbf}.txt")
			case "$st" in absent|ours|edited) EXTRA_TXT_CHANGE=1 ;; esac     # kept/current: no change
		fi
	done <<EOF
$RBF_EXTRA
EOF
	return $ok
}
extras_report() {
	[ -n "$RBF_EXTRA" ] || return 0
	local x want have
	want=$(mf "artifact.$CORE_ART.sha256" | tr 'A-Z' 'a-z')
	while IFS= read -r x; do
		[ -n "$x" ] || continue
		have=$(sha_of "$x" || printf '')
		printf '  %-9s %s  %s\n' "core+" "$([ "$have" = "$want" ] && printf ' ok ' || printf 'DIFF')" "$x"
		[ -n "$TXT_ART" ] && printf '  %-9s %s  %s\n' ".txt+" "$(extra_txt_state "${x%.rbf}.txt")" "${x%.rbf}.txt"
	done <<EOF
$RBF_EXTRA
EOF
	return 0
}

# extras_plan - phase 0: name every other core and the .txt beside it (and classify that .txt)
extras_plan() {
	EXTRA_TXT_PLAN=""
	[ -n "$RBF_EXTRA" ] || return 0
	local x t st
	while IFS= read -r x; do
		[ -n "$x" ] || continue
		dest_allow "$x" "$(basename "$x")" || exit 2
		say "      core -> $x  (one more BigMig core: updated too)"
		if [ -n "$TXT_ART" ]; then
			t="${x%.rbf}.txt"; st=$(extra_txt_state "$t")
			[ "$st" = notfile ] && die "$(basename "$t") is not a file"
			say "      .txt -> $t  ($st)"
			EXTRA_TXT_PLAN="$EXTRA_TXT_PLAN$t$TAB$st
"
		fi
	done <<EOF
$RBF_EXTRA
EOF
	return 0
}
# extras_txt_decide - phase 3: state -> action (install | replace | keep | ""), asking for an edit
extras_txt_decide() {
	[ -n "$EXTRA_TXT_PLAN" ] || return 0
	local t st a out=""
	while IFS="$TAB" read -r t st <&3; do
		[ -n "$t" ] || continue
		a=""
		case "$st" in
			absent)  a=install; say "      $t: none yet, the release's is installed" ;;
			ours)    a=replace; say "      $t: an older .txt of ours, replaced (backed up first)" ;;
			current) say "      $t is already the release's" ;;
			kept)    a=keep;    say "      $t is your own edit, and you chose to keep it: kept" ;;
			edited)  say "      ⚠ $t is not one BigMig published (it was edited).  Yours, then the release's:"
			         show_txt yours "$t"
			         show_txt release "$WORK/$CORE_ART.sidecar.ok"
			         if txt_ask; then a=replace; say "      -> replacing yours (backed up first)"
			         else             a=keep;    say "      -> keeping yours"; fi ;;
		esac
		out="$out$t$TAB$a
"
	done 3<<EOF
$EXTRA_TXT_PLAN
EOF
	EXTRA_TXT_PLAN="$out"
	return 0
}
extras_backup() {   # phase 4
	[ -n "$RBF_EXTRA" ] || return 0
	local x t a
	while IFS= read -r x; do [ -n "$x" ] && backup_one "$x"; done <<EOF
$RBF_EXTRA
EOF
	while IFS="$TAB" read -r t a; do
		[ -n "$t" ] || continue
		case "$a" in install|replace) backup_one "$t" ;; esac
	done <<EOF
$EXTRA_TXT_PLAN
EOF
	return 0
}
# extras_commit - phase 5, RIGHT AFTER the main core (the firmware still goes last: plan_build (c))
extras_commit() {
	local x t a
	while IFS= read -r x; do
		[ -n "$x" ] || continue
		commit_one "$WORK/$CORE_ART.ok" "$x" 0 || return 1
	done <<EOF
$RBF_EXTRA
EOF
	while IFS="$TAB" read -r t a; do
		[ -n "$t" ] || continue
		case "$a" in
			install|replace) commit_one "$WORK/$CORE_ART.sidecar.ok" "$t" 0 || return 1 ;;
			keep) say "  KEEPING your $t (your edit)" ;;
		esac
	done <<EOF
$EXTRA_TXT_PLAN
EOF
	return 0
}

# ══ 6 . --check ══════════════════════════════════════════════════════════════════════════════
do_check() {
	preflight
	manifest_load "${CHANNEL:-$(stamp_get channel 2>/dev/null || printf '%s' "$CHANNEL_DEFAULT")}"
	check_compute
	exit "$CODE"
}
check_compute() {
	resolve_paths
	plan_build
	LATEST=$(mf release.tag)
	installed_resolve

	local name dest have want current=1
	for name in $PLAN_ROLES; do
		dest=$(dest_of "$name")
		have=$(sha_of "$dest" || printf '')
		want=$(mf "artifact.$name.sha256" | tr 'A-Z' 'a-z')
		[ "$have" = "$want" ] || { current=0; break; }
	done
	txt_classify
	guest_resolve
	extras_current || current=0
	local extra="" txtnew=0
	case "$TXT_STATE" in absent|ours|edited) txtnew=1 ;; esac
	[ "$EXTRA_TXT_CHANGE" = 1 ] && txtnew=1
	[ "$txtnew" = 1 ] && extra="txt"
	[ "$GUEST_STATE" = absent ] && extra="$extra guest"
	# 1.1.1: the same facts, for the OSD to say what is new (the result file's `changes=`)
	CHANGES=""
	[ "$current" = 1 ] || CHANGES="set"
	[ "$txtnew" = 1 ] && CHANGES="${CHANGES:+$CHANGES }txt"
	[ "$GUEST_STATE" = absent ] && CHANGES="${CHANGES:+$CHANGES }guest"

	case "$INSTALLED_KIND" in
		changed)
			STATUS="repair"; CODE=1
			REASON="installed files changed"
			;;
		*)
			if [ "$current" = 1 ] && [ -z "$extra" ]; then
				STATUS="current"; CODE=0; REASON="up to date"
			else
				STATUS="update"; CODE=1
				case "$current:$extra" in
					0:*)          REASON="$LATEST available" ;;
					*:"txt guest") REASON="new .txt + guest HDF" ;;
					*:txt)        REASON="new BigMig .txt available" ;;
					*)            REASON="new guest HDF available" ;;
				esac
			fi
			;;
	esac
	[ -n "$INSTALLED" ] || INSTALLED="unknown"
	result_write
	say "channel   : ${CHANNEL}"
	say "installed : $INSTALLED  ($INSTALLED_KIND)"
	say "latest    : $LATEST"
	say "status    : $STATUS  ($REASON)"
	for name in $PLAN_ROLES; do
		dest=$(dest_of "$name")
		have=$(sha_of "$dest" || printf '(absent)')
		want=$(mf "artifact.$name.sha256" | tr 'A-Z' 'a-z')
		printf '  %-9s %s  have %.8s  want %.8s\n' "$name" \
			"$([ "$have" = "$want" ] && printf ' ok ' || printf 'DIFF')" "$have" "$want"
	done
	report_txt_and_guest
	extras_report
	return 0
}

report_txt_and_guest() {
	case "$TXT_STATE" in
		current) printf '  %-9s  ok   have %.8s  want %.8s\n' ".txt" "$TXT_HAVE" "$TXT_WANT" ;;
		absent)  printf '  %-9s NEW   have (absent)  want %.8s  (installed)\n' ".txt" "$TXT_WANT" ;;
		ours)    printf '  %-9s OLD   have %.8s  want %.8s  (ours, from %s: replaced)\n' \
		                ".txt" "$TXT_HAVE" "$TXT_WANT" "$TXT_TAGS" ;;
		edited)  printf '  %-9s EDIT  have %.8s  want %.8s  (not ours: you will be asked)\n' \
		                ".txt" "$TXT_HAVE" "$TXT_WANT" ;;
		kept)    printf '  %-9s KEPT  have %.8s  want %.8s  (kept, as you chose)\n' \
		                ".txt" "$TXT_HAVE" "$TXT_WANT" ;;
	esac
	case "$GUEST_STATE" in
		same)      printf '  %-9s  ok   %s\n' guest "$GUEST_PATH" ;;
		diff)      printf '  %-9s LEFT  %s differs from the release copy: never overwritten\n' \
		                  guest "$GUEST_PATH" ;;
		delivered) printf '  %-9s  ok   %s delivered before, since removed\n' guest "$GUEST_FILE" ;;
		absent)    printf '  %-9s NEW   %s -> %s/\n' guest "$GUEST_FILE" "$(dirname "$GUEST_PATH")" ;;
	esac
	return 0
}

# ══ 7 . --install ════════════════════════════════════════════════════════════════════════════
fetch_to() {   # fetch_to <url> <dest.part>
	if [ -n "$MANIFEST_FILE" ] && [ -n "${BIGMIG_LOCAL_ASSETS:-}" ]; then
		cp "$BIGMIG_LOCAL_ASSETS/$(basename "$1")" "$2" 2>/dev/null || return 1
		return 0
	fi
	# shellcheck disable=SC2086
	curl $CURL_OPTS -o "$2" "$1"
}

verify_file() {   # verify_file <path> <sha256> <size>
	local got_s got_h
	got_s=$(wc -c < "$1" | tr -d ' ') || return 1
	[ "$got_s" = "$3" ] || { warn "size $got_s, expected $3"; return 1; }
	got_h=$(sha_of "$1") || return 1
	[ "$got_h" = "$(printf '%s' "$2" | tr 'A-Z' 'a-z')" ] \
		|| { warn "sha256 $got_h, expected $2"; return 1; }
	return 0
}

commit_one() {
	local src="$1" dest="$2" x="${3:-0}" base
	base=$(basename "$dest")
	dest_allow "$dest" "$base" || return 1
	[ -d "$(dirname "$dest")" ] || mkdir -p "$(dirname "$dest")" \
		|| { warn "cannot create $(dirname "$dest")"; return 1; }
	cp "$src" "$dest.new" || { warn "cannot write $dest.new"; return 1; }
	if [ "$x" = 1 ]; then
		chmod +x "$dest.new" || { warn "cannot chmod +x $dest.new"; return 1; }
	fi
	mv -f "$dest.new" "$dest" || { warn "cannot rename into $dest"; return 1; }
	sync
	commit_record "$dest"
	local got want
	got=$(sha_of "$dest") || return 1
	want=$(sha_of "$src")
	[ "$got" = "$want" ] || { warn "$dest is $got after the move"; return 1; }
	if [ "$x" = 1 ] && [ ! -x "$dest" ]; then
		warn "$dest is not executable after install"
		return 1
	fi
	say "  installed $dest  [${got:0:8} verified in place$([ "$x" = 1 ] && printf ', +x')]"
	return 0
}

BACKUP_DIR=""
backup_prepare() {
	mkdir -p "$BACKUPS" || die "cannot create $BACKUPS"
	local tagname; tagname=$(printf '%s' "${INSTALLED:-unknown}" | LC_ALL=C tr -c 'A-Za-z0-9._-' '_')
	BACKUP_DIR="$BACKUPS/$tagname-$(date +%s)"
	mkdir -p "$BACKUP_DIR" || die "cannot create $BACKUP_DIR"
	: > "$BACKUP_DIR/restore.list"
}
backup_one() {   # backup_one <path>
	[ -f "$1" ] || { say "  (no previous $1 to back up)"; return 0; }
	local base name i=2; base=$(basename "$1"); name="$base"
	while [ -e "$BACKUP_DIR/$name" ]; do name="$base.$i"; i=$((i+1)); done
	cp "$1" "$BACKUP_DIR/$name" || die "cannot back up $1"
	printf '%s\t%s\n' "$name" "$1" >> "$BACKUP_DIR/restore.list"
	say "  backed up $1  [$(sha_of "$BACKUP_DIR/$name" | cut -c1-8)]"
}
backup_rotate() {
	local n; n=$(ls -1d "$BACKUPS"/*/ 2>/dev/null | wc -l | tr -d ' ')
	while [ "$n" -gt "$BACKUP_KEEP" ]; do
		local oldest; oldest=$(ls -1dt "$BACKUPS"/*/ 2>/dev/null | tail -1)
		[ -n "$oldest" ] || break
		say "  rotating out the oldest backup: $oldest"
		rm -rf "$oldest"
		n=$((n-1))
	done
}
COMMITTED=""
commit_record() { COMMITTED="$COMMITTED$1
"; }
rollback() {
	warn "ROLLING BACK from $BACKUP_DIR"
	if [ -z "$COMMITTED" ]; then
		warn "  nothing had been moved into place yet — the card is untouched"
		warn "  the backup directory is LEFT IN PLACE: $BACKUP_DIR"
		return
	fi
	local path base bname rev="" p
	while IFS= read -r p; do                          # reverse: undo the newest first
		[ -n "$p" ] && rev="$p
$rev"
	done <<EOF
$COMMITTED
EOF
	while IFS= read -r path; do
		[ -n "$path" ] || continue
		base=$(basename "$path")
		dest_allow "$path" "$base" || continue
		# 1.2.0: the backup is found by the PATH it came from (restore.list), not by its basename
		bname=$(awk -F'\t' -v p="$path" '$2==p{print $1; exit}' "$BACKUP_DIR/restore.list" 2>/dev/null)
		if [ -n "$bname" ] && [ -f "$BACKUP_DIR/$bname" ]; then
			cp "$BACKUP_DIR/$bname" "$path.new" && mv -f "$path.new" "$path" && sync \
				&& warn "  restored $path  [$(sha_of "$path" | cut -c1-8)]" \
				|| warn "  ⛔ COULD NOT RESTORE $path — the backup is still at $BACKUP_DIR/$bname"
		else
			rm -f "$path" && sync && warn "  removed $path (there was no previous one)"
		fi
	done <<EOF
$rev
EOF
	warn "  untouched: everything not listed above"
	warn "  the backup directory is LEFT IN PLACE: $BACKUP_DIR"
}

stamp_write() {
	local d; d=$(dirname "$STAMP"); mkdir -p "$d" || die "cannot create $d"
	local name dest t a
	{
		printf 'stamp=2\n'
		printf 'channel=%s\n' "$CHANNEL"
		printf 'tag=%s\n' "$LATEST"
		printf 'installed=%s\n' "$(date -u '+%Y-%m-%dT%H:%M:%SZ' 2>/dev/null || printf 'unknown')"
		printf 'updater=%s\n' "$UPDATER_VERSION"
		for name in $PLAN_ROLES; do
			dest=$(dest_of "$name")
			printf 'path.%s=%s\n'   "$name" "$dest"
			printf 'sha256.%s=%s\n' "$name" "$(sha_of "$dest")"
			printf 'version.%s=%s\n' "$name" "$(mfd "artifact.$name.version" "")"
		done
		if [ -n "$TXT_ART" ]; then
			printf 'txt.path=%s\n'    "$TXT_PATH"
			printf 'txt.release=%s\n' "$TXT_WANT"
			case "$TXT_ACTION" in
				install) printf 'txt.action=installed\n' ;;
				replace) printf 'txt.action=replaced\n' ;;
				keep)    printf 'txt.action=kept\n' ;;
				*)       printf 'txt.action=current\n' ;;
			esac
		fi
		# 1.2.0: "keep mine" for the .txt beside each OTHER core, keyed by its path (review F5)
		if [ -n "$EXTRA_TXT_PLAN" ]; then
			printf '%s' "$EXTRA_TXT_PLAN" | while IFS="$TAB" read -r t a; do
				[ "$a" = keep ] && printf 'txtkept.%s=%s\n' "$(txt_key "$t")" "$TXT_WANT"
			done
		fi
		if [ -n "$GUEST_NAME" ]; then
			printf 'guest.file=%s\n'  "$GUEST_FILE"
			printf 'guest.path=%s\n'  "$GUEST_PATH"
			printf 'guest.state=%s\n' "$GUEST_STATE"
			case "$GUEST_STATE" in
				same|delivered|absent) printf 'guest.sha256=%s\n' "$GUEST_WANT" ;;
			esac
		fi
	} > "$STAMP.new" && mv -f "$STAMP.new" "$STAMP" && sync \
		|| die "cannot write the version stamp"
	say "  stamp written: $STAMP"
}

do_install() {
	if [ "$MANIFEST_LOADED" != 1 ]; then      # the console has done both already
		preflight
		manifest_load "${CHANNEL:-$(stamp_get channel 2>/dev/null || printf '%s' "$CHANNEL_DEFAULT")}"
	fi
	resolve_paths
	plan_build
	LATEST=$(mf release.tag)
	installed_resolve

	say "════════════════════════════════════════════════"
	say " BigMig update  ($UPDATER_VERSION, protocol $UPDATER_PROTO)"
	say "════════════════════════════════════════════════"
	say " channel   : $CHANNEL"
	say " installed : ${INSTALLED:-unknown}  ($INSTALLED_KIND)"
	say " target    : $LATEST"
	local gset="" n
	for n in $(mf set); do [ "$(mfd "artifact.$n.role" "")" = guest ] && gset=" + guest HDF"; done
	say " set       : $PLAN_ROLES$gset   (all or nothing)"
	say ""
	if [ "$INSTALLED_KIND" = changed ]; then
		warn "the installed files do not match the stamp — this will REPLACE the whole set."
	fi
	if [ "$INSTALLED_KIND" = unknown ] && [ "$FRESH_CORE" != 1 ]; then
		warn "the installed set matches no release we have published (custom or modified)."
		warn "the FULL set will be installed; nothing partial."
	fi

	# ── phase 0 . plan.  Resolve the .rbf, check bootcore=, name every destination.
	say "[0/7] plan"
	local name dest inst
	local relfile
	for name in $PLAN_ROLES; do
		inst=$(mf "artifact.$name.install")
		dest=$(dest_of "$name")
		dest_allow "$dest" "$(basename "$dest")" || exit 2
		relfile=$(mfd "artifact.$name.file" "")
		say "      $name -> $dest"
		if [ -n "$relfile" ] && [ "$relfile" != "$(basename "$dest")" ]; then
			say "            ⚠ keeps its current name; the release calls it $relfile"
			say "              (we never rename a core in place — $STAMP is the record)"
		fi
	done
	txt_classify
	guest_resolve
	[ -n "$TXT_ART" ] && say "      .txt -> $TXT_PATH  ($TXT_STATE)"
	[ "$FRESH_CORE" = 1 ] && say "      (a FIRST install: this card has no BigMig core yet; it goes to $FRESH_CORE_DIR/)"
	extras_plan
	case "$GUEST_STATE" in
		same)
			say "      guest -> $GUEST_PATH  (already on the card)" ;;
		diff)
			say "      guest -> ⚠ $GUEST_PATH already exists and DIFFERS from the release's copy."
			say "               It is NOT overwritten: it may be mounted, and the Amiga writes to a"
			say "               mounted disk.  If you want the release's copy, rename or remove yours"
			say "               and run Check Updates again." ;;
		delivered)
			say "      guest -> $GUEST_FILE was delivered before and has since been removed: not again" ;;
		absent)
			dest_allow "$GUEST_PATH" "$(basename "$GUEST_PATH")" || exit 2
			say "      guest -> $GUEST_PATH  (a new file, beside the ones already there)" ;;
	esac
	bootcore_check

	say "[1/7] space"
	local total=0 sz
	for name in $PLAN_ROLES; do
		sz=$(mf "artifact.$name.size"); total=$((total+sz))
		sz=$(mfd "artifact.$name.sidecar.size" 0); total=$((total+sz))
	done
	if [ "$GUEST_STATE" = absent ]; then
		sz=$(mf "artifact.$GUEST_NAME.size"); total=$((total+sz))
	fi
	if [ -n "$RBF_EXTRA" ]; then
		local nx; nx=$(printf '%s\n' "$RBF_EXTRA" | grep -c . || true)
		sz=$(( $(mf "artifact.$CORE_ART.size") + $(mfd "artifact.$CORE_ART.sidecar.size" 0) ))
		total=$((total + nx * sz))
	fi
	local need_kb=$(( (total * 2) / 1024 + 1024 ))
	local free_kb; free_kb=$(df -k "$FAT" | awk 'NR==2{print $4}')
	case "${free_kb:-}" in
		''|*[!0-9]*) warn "cannot read free space on $FAT — continuing" ;;
		*) [ "$free_kb" -ge "$need_kb" ] \
			|| die "need ${need_kb}K free, have ${free_kb}K" ;;
	esac
	say "      need ~${need_kb}K, free ${free_kb:-?}K"

	say "[2/7] download + verify"
	lock_take
	rm -rf "$WORK"; mkdir -p "$WORK" || die "cannot create $WORK"
	for name in $PLAN_ROLES; do
		local url sha size
		url=$(mf "artifact.$name.url"); sha=$(mf "artifact.$name.sha256")
		size=$(mf "artifact.$name.size")
		say "      $name  <- $url"
		fetch_to "$url" "$WORK/$name.part" || { rm -rf "$WORK"; die "download failed: $name"; }
		verify_file "$WORK/$name.part" "$sha" "$size" \
			|| { rm -rf "$WORK"; die "checksum mismatch: $name"; }
		mv "$WORK/$name.part" "$WORK/$name.ok" || { rm -rf "$WORK"; die "cannot stage $name"; }
		say "      $name  verified  [${sha:0:8}]"
		# the core's sidecar rides with it, verified the same way
		if mf "artifact.$name.sidecar.url" >/dev/null 2>&1; then
			url=$(mf "artifact.$name.sidecar.url"); sha=$(mf "artifact.$name.sidecar.sha256")
			size=$(mf "artifact.$name.sidecar.size")
			fetch_to "$url" "$WORK/$name.sidecar.part" \
				|| { rm -rf "$WORK"; die "download failed: $name .txt"; }
			verify_file "$WORK/$name.sidecar.part" "$sha" "$size" \
				|| { rm -rf "$WORK"; die "checksum mismatch: $name .txt"; }
			mv "$WORK/$name.sidecar.part" "$WORK/$name.sidecar.ok" \
				|| { rm -rf "$WORK"; die "cannot stage $name .txt"; }
			say "      $name .txt verified  [${sha:0:8}]"
		fi
	done
	if [ "$GUEST_STATE" = absent ]; then
		local url sha size
		url=$(mf "artifact.$GUEST_NAME.url"); sha=$(mf "artifact.$GUEST_NAME.sha256")
		size=$(mf "artifact.$GUEST_NAME.size")
		say "      guest HDF  <- $url"
		fetch_to "$url" "$WORK/guest-hdf.part" || { rm -rf "$WORK"; die "download failed: guest HDF"; }
		verify_file "$WORK/guest-hdf.part" "$sha" "$size" \
			|| { rm -rf "$WORK"; die "checksum mismatch: guest HDF"; }
		mv "$WORK/guest-hdf.part" "$WORK/guest-hdf.ok" || { rm -rf "$WORK"; die "cannot stage the guest HDF"; }
		say "      guest HDF  verified  [${sha:0:8}]"
	fi

	say "[3/7] boot arguments (.txt)"
	txt_decide
	extras_txt_decide

	trap '' INT TERM HUP PIPE
	say "[4/7] backup"
	backup_prepare
	for name in $PLAN_ROLES; do backup_one "$(dest_of "$name")"; done
	[ -n "$TXT_PATH" ] && backup_one "$TXT_PATH"
	extras_backup
	say "      backup set: $BACKUP_DIR"

	say "[5/7] install"
	local ok=1 x
	if [ "$GUEST_STATE" = absent ]; then guest_commit || ok=0; fi
	if [ "$ok" = 1 ]; then
		for name in $PLAN_ROLES; do
			dest=$(dest_of "$name")
			x=0; [ "$(mfd "artifact.$name.running_binary" false)" = true ] && x=1
			commit_one "$WORK/$name.ok" "$dest" "$x" || { ok=0; break; }
			if [ "$name" = "$TXT_ART" ] && [ -f "$WORK/$name.sidecar.ok" ]; then
				sidecar_commit "$name" || { ok=0; break; }
			fi
			if [ "$name" = "$CORE_ART" ] && [ -n "$RBF_EXTRA" ]; then
				extras_commit || { ok=0; break; }
			fi
		done
	fi
	if [ "$ok" != 1 ]; then
		rollback
		die "install failed - rolled back"
	fi

	say "[6/7] stamp"
	stamp_write

	# ── phase 7 . tidy
	say "[7/7] tidy"
	rm -rf "$WORK"
	backup_rotate
	ini_ensure
	script_self_install
	say ""
	if [ "$FRESH_CORE" = 1 ]; then
		say "✅ BigMig $LATEST is installed."
		say "   Next: in the MiSTer menu open Computer -> BigMig.  The board restarts once while BigMig"
		say "   starts: that is normal.  (If it does not start, reboot the MiSTer once and try again.)"
	else
		say "✅ BigMig $LATEST is installed.  Restart the MiSTer to use it (its new Main starts on"
		say "   the next boot)."
	fi
	if [ -n "$INI_FAILED" ]; then
		say ""
		say "⚠ MiSTer.ini could not be updated ($INI_FAILED ).  Add these two lines at its end yourself,"
		say "  or BigMig will start with MiSTer's own Main instead of its own:"
		say "      [BigMig]"
		say "      main=$INI_MAIN"
	fi
	if [ -n "$RBF_EXTRA" ]; then
		say ""
		say "   Note: this card keeps more than one BigMig core.  They are all the same now, but the"
		say "   OSD's Check Updates works with ONE: delete the copies you do not use when you can."
	fi
	if [ "$GUEST_DONE" = 1 ]; then
		say ""
		say "   The guest disk of this release is now on your card:"
		say "      $GUEST_PATH"
		say "   In the OSD, mount it in a free hard-disk slot, start the Amiga, open the"
		say "   disk and double-click Install: it installs BigMig's Amiga-side files."
	fi
	if [ "$TXT_ACTION" = keep ]; then
		say ""
		say "   Your .txt was KEPT as it is: $TXT_PATH"
		if [ -n "$TXT_SAVED" ]; then
			say "   The release's .txt is saved here:"
			say "      $TXT_SAVED"
			say "   To use it later:  cp '$TXT_SAVED' '$TXT_PATH'"
			say "   and reboot.  (Only the last $BACKUP_KEEP updates' backups are kept: copy it before then.)"
		fi
	fi
	notes
	STATUS="current"; INSTALLED="$LATEST"; REASON="installed $LATEST"; CODE=0; CHANGES=""
	result_write
	[ "$CONSOLE" = 1 ] && { say ""; say "BigMig: installed $LATEST"; }
	pause_if_console
	exit 0
}

lock_take() {
	if ! mkdir "$LOCK_DIR" 2>/dev/null; then
		local pid; pid=$(cat "$LOCK_DIR/pid" 2>/dev/null)
		if [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null; then
			die "another BigMig update is running"
		fi
		rm -rf "$LOCK_DIR"; mkdir "$LOCK_DIR" 2>/dev/null || die "cannot take $LOCK_DIR"
	fi
	printf '%s\n' "$$" > "$LOCK_DIR/pid"; LOCK_OWNED=1
}

# ══ 7b . the .txt decision, the question, the two commits of 1.1.0 ═══════════════════════════
TXT_ACTION=""; TXT_SAVED=""; GUEST_DONE=0

# txt_decide - TXT_STATE (txt_classify) -> TXT_ACTION: install | replace | keep | "" (nothing).
txt_decide() {
	TXT_ACTION=""
	case "$TXT_STATE" in
		'')      say "      (this release carries no .txt)" ;;
		current) say "      $TXT_PATH is already the release's" ;;
		absent)  TXT_ACTION=install
		         say "      no .txt beside the core: the release's is installed as $TXT_PATH" ;;
		ours)    TXT_ACTION=replace
		         say "      $TXT_PATH"
		         say "      is a .txt BigMig published ($TXT_TAGS), unchanged:"
		         say "      it is replaced by the release's; yours is backed up first." ;;
		kept)    TXT_ACTION=keep
		         say "      $TXT_PATH is your own edit, and you already chose to keep it"
		         say "      over this release's .txt: kept (the release's copy is saved again)." ;;
		edited)  say "      ⚠ This release has a NEW BigMig .txt: the boot arguments Linux reads when"
		         say "        BigMig starts.  Yours is not one BigMig published: it was edited, by you"
		         say "        or by a tool.  Yours, then the release's:"
		         say ""
		         show_txt yours "$TXT_PATH"
		         show_txt release "$WORK/$TXT_ART.sidecar.ok"
		         say ""
		         say "        You should take the new one.  Yours is backed up first; answer N"
		         say "        and it stays exactly as it is."
		         if txt_ask; then
		             TXT_ACTION=replace; say "      -> replacing yours (backed up first)"
		         else
		             TXT_ACTION=keep;    say "      -> keeping yours"
		         fi ;;
	esac
	return 0
}

txt_ask() {
	case "$TXT_ANSWER" in
		yes) say "        (answered by BIGMIG_TXT_REPLACE=yes)"; return 0 ;;
		no)  say "        (answered by BIGMIG_TXT_REPLACE=no)";  return 1 ;;
	esac
	if [ ! -t 0 ]; then
		say "        (no terminal to ask on: keeping yours)"
		return 1
	fi
	local a=""
	if ! read -r -t "$TXT_TIMEOUT" -p "        Replace your .txt with the release's? [y/N] " a; then
		say ""
		say "        (no answer within ${TXT_TIMEOUT} s: keeping yours)"
		return 1
	fi
	case "$a" in y|Y|yes|Yes|YES) return 0 ;; esac
	return 1
}

sidecar_commit() {   # sidecar_commit <artifact>
	local name="$1" saved
	case "$TXT_ACTION" in
		install|replace)
			commit_one "$WORK/$name.sidecar.ok" "$TXT_PATH" 0 ;;
		keep)
			saved="$BACKUP_DIR/$(basename "$TXT_PATH").from-release"
			say "  KEEPING your $TXT_PATH (your edit); the release's copy is at"
			if cp "$WORK/$name.sidecar.ok" "$saved" 2>/dev/null; then
				TXT_SAVED="$saved"
				say "    $saved"
			else
				warn "    (it could not be saved in $BACKUP_DIR: take it from the release page)"
			fi
			return 0 ;;
		*)  return 0 ;;
	esac
}

guest_commit() {
	local dest="$GUEST_PATH" dir got
	dir=$(dirname "$dest")
	dest_allow "$dest" "$(basename "$dest")" || return 1
	if [ -e "$dest" ]; then warn "$dest appeared since the plan: NOT overwriting it"; return 1; fi
	mkdir -p "$dir" || { warn "cannot create $dir"; return 1; }
	cp "$WORK/guest-hdf.ok" "$dest.new" || { rm -f "$dest.new"; warn "cannot write $dest.new"; return 1; }
	mv -n "$dest.new" "$dest" 2>/dev/null
	if [ -e "$dest.new" ]; then
		rm -f "$dest.new"
		warn "could not move the guest HDF into place without replacing $dest: NOT overwriting it"
		return 1
	fi
	sync
	commit_record "$dest"
	got=$(sha_of "$dest") || return 1
	[ "$got" = "$GUEST_WANT" ] || { warn "$dest is $got after the move"; return 1; }
	GUEST_DONE=1; GUEST_STATE=same
	say "  delivered $dest  [${got:0:8} verified in place]"
	return 0
}

pause_if_console() {
	[ "$CONSOLE" = 1 ] && return 0
	[ -t 0 ] && [ -t 1 ] || return 0
	local k=""
	say ""
	read -r -s -n 1 -t 600 -p "Press any key to go back to the menu " k || :
	say ""
	return 0
}

bootcore_check() {
	local ini="$FAT/MiSTer.ini"
	[ -f "$ini" ] || return 0
	local bc; bc=$(awk -F= 'tolower($1) ~ /^[ \t]*bootcore[ \t]*$/ {gsub(/[ \t\r]/,"",$2); print $2; exit}' "$ini")
	[ -n "${bc:-}" ] || return 0
	say "      MiSTer.ini bootcore=$bc  (we install in place, so it keeps working)"
}

INI_MAIN="MiSTer_BigMig"; INI_CHANGED=""; INI_FAILED=""
ini_files() {
	printf '%s\n' "$FAT/MiSTer.ini"
	ls -f "$FAT" 2>/dev/null | LC_ALL=C awk 'tolower($0) ~ /^mister_.*\.ini$/' | head -n 3 \
		| while IFS= read -r n; do [ -f "$FAT/$n" ] && printf '%s\n' "$FAT/$n"; done
	return 0
}
ini_allow() {
	local b; b=$(basename "$1")
	if [ "$1" = "$FAT/$b" ]; then
		case "$(printf '%s' "$b" | LC_ALL=C tr 'A-Z' 'a-z')" in
			mister.ini) return 0 ;;
			mister_*.ini) case "$b" in *..*) : ;; *) return 0 ;; esac ;;
		esac
	fi
	die "REFUSED: '$1' is not a MiSTer ini this may edit"
}
ini_scan() {
	[ -f "$1" ] || { printf 'absent\t0\t0\t0\t0\t0\t\n'; return 0; }
	LC_ALL=C awk -v want="$INI_MAIN" '
		{
			line = $0
			if (NR == 1) {
				if ($0 ~ /\r$/) crlf = 1
				if (substr(line, 1, 3) == "\357\273\277") line = substr(line, 4)
			}
			sub(/\r$/, "", line)
			i = index(line, ";"); if (i > 0) line = substr(line, 1, i - 1)
			sub(/^[ \t]+/, "", line); sub(/[ \t]+$/, "", line)
		}
		substr(line, 1, 1) == "[" {
			n = substr(line, 2); i = index(n, "]"); if (i > 0) n = substr(n, 1, i - 1)
			ln = tolower(n); exact = (ln == "bigmig"); applies = (exact || ln == "mister")
			w = 0; for (k = 1; k <= length(n); k++) if (substr(n, k, 1) == "*") w = k
			if (w > 0 && tolower(substr(n, 1, w - 1)) == substr("bigmig", 1, w - 1)) applies = 1
			if (exact) { hdr = NR; seen = 1 }
			next
		}
		applies && tolower(line) ~ /^main[ \t]*=/ {
			v = line; sub(/^[^=]*=[ \t]*/, "", v)
			val = v; ml = NR; wild = !exact; have = 1
		}
		END {
			if (!have) st = (seen ? "nomain" : "nosection")
			else if (val == "") st = "empty"
			else if (tolower(val) == tolower(want)) st = "ours"
			else st = "other"
			printf "%s\t%d\t%d\t%d\t%d\t%d\t%s\n", st, hdr, (wild ? 0 : ml), crlf, NR, wild, val
		}' "$1"
}
ini_write() {   # ini_write <file> <create|append|insert|replace> <hdr line> <main line> <crlf> <lines>
	local f="$1" op="$2" hl="$3" ml="$4" crlf="$5" lines="$6" nl_end=1 add=0 st2 n2 last a="" b=""
	ini_allow "$f"
	rm -f "$f.new"
	if [ "$op" = create ]; then
		printf '[BigMig]\nmain=%s\n' "$INI_MAIN" > "$f.new" || { rm -f "$f.new"; warn "cannot write $f.new"; return 1; }
		add=2
	else
		if [ -s "$f" ] && [ "$(tail -c 1 "$f" | od -An -tx1 | tr -d ' \n')" != "0a" ]; then nl_end=0; fi
		case "$op" in
			append)  add=2
			         last=$(tail -n 1 "$f" | tr -d '\r')
			         [ "$lines" -gt 0 ] && [ -n "$last" ] && add=3 ;;      # a blank line before it
			insert)  add=1 ;;
			replace) add=0 ;;
		esac
		LC_ALL=C awk -v op="$op" -v hl="$hl" -v ml="$ml" -v crlf="$crlf" -v nl_end="$nl_end" -v want="$INI_MAIN" '
			BEGIN { eol = (crlf == 1) ? "\r\n" : "\n" }
			{ l[NR] = $0 }
			END {
				for (i = 1; i <= NR; i++) {
					if (op == "replace" && i == ml) printf "main=%s%s", want, ((l[i] ~ /\r$/) ? "\r" : "")
					else printf "%s", l[i]
					if (i < NR || nl_end == 1) printf "\n"
					if (op == "insert" && i == hl) {
						if (i == NR && nl_end != 1) printf "%s", eol
						printf "main=%s%s", want, eol
					}
				}
				if (op == "append") {
					if (NR > 0 && nl_end != 1) printf "%s", eol
					if (NR > 0 && l[NR] != "" && l[NR] != "\r") printf "%s", eol
					printf "[BigMig]%smain=%s%s", eol, want, eol
				}
			}' "$f" > "$f.new" || { rm -f "$f.new"; warn "cannot write $f.new"; return 1; }
	fi
	IFS="$TAB" read -r st2 _ _ _ n2 _ _ <<EOF
$(ini_scan "$f.new")
EOF
	case "$op" in
		append)  a=$(LC_ALL=C awk '{ sub(/\r$/, "") } 1' "$f" | cksum)
		         b=$(LC_ALL=C awk -v n="$lines" 'NR <= n { sub(/\r$/, ""); print }' "$f.new" | cksum) ;;
		insert)  a=$(LC_ALL=C awk '{ sub(/\r$/, "") } 1' "$f" | cksum)
		         b=$(LC_ALL=C awk -v n=$((hl + 1)) 'NR != n { sub(/\r$/, ""); print }' "$f.new" | cksum) ;;
		replace) a=$(LC_ALL=C awk -v n="$ml" 'NR != n { sub(/\r$/, ""); print }' "$f" | cksum)
		         b=$(LC_ALL=C awk -v n="$ml" 'NR != n { sub(/\r$/, ""); print }' "$f.new" | cksum) ;;
	esac
	if [ "$st2" != ours ] || [ "$n2" -ne $((lines + add)) ] || [ "$a" != "$b" ]; then
		rm -f "$f.new"
		warn "$(basename "$f") was NOT changed: the edited copy did not check out ($st2, $n2 lines)"
		return 1
	fi
	[ -f "$f" ] && backup_one "$f"
	if ! { mv -f "$f.new" "$f" && sync; }; then
		rm -f "$f.new"; warn "cannot rename into $f"; return 1
	fi
	case "$op" in
		create)  say "      $(basename "$f"): created, with [BigMig] main=$INI_MAIN" ;;
		append)  say "      $(basename "$f"): [BigMig] main=$INI_MAIN  (section added at the end)" ;;
		insert)  say "      $(basename "$f"): main=$INI_MAIN added under [BigMig]" ;;
		replace) say "      $(basename "$f"): [BigMig] main= is now $INI_MAIN" ;;
	esac
	return 0
}
ini_ask() {   # ini_ask -> 0 = make BigMig run its own Main.  No terminal / no answer / not yes: keep.
	case "$INI_ANSWER" in
		yes) say "        (answered by BIGMIG_INI_REPLACE=yes)"; return 0 ;;
		no)  say "        (answered by BIGMIG_INI_REPLACE=no)";  return 1 ;;
	esac
	if [ ! -t 0 ]; then say "        (no terminal to ask on: kept)"; return 1; fi
	local a=""
	if ! read -r -t "$TXT_TIMEOUT" -p "        Make BigMig run $INI_MAIN, its own Main, instead? [y/N] " a; then
		say ""; say "        (no answer within ${TXT_TIMEOUT} s: kept)"; return 1
	fi
	case "$a" in y|Y|yes|Yes|YES) return 0 ;; esac
	return 1
}
ini_ensure() {
	say "[+] MiSTer.ini: the [BigMig] section"
	local f st hl ml crlf n wild v op
	while IFS= read -r f <&3; do        # fd 3: ini_ask() reads the terminal
		[ -n "$f" ] || continue
		if [ -e "$f" ] && [ ! -f "$f" ]; then warn "$(basename "$f") is not a file: left alone"; continue; fi
		IFS="$TAB" read -r st hl ml crlf n wild v <<EOF
$(ini_scan "$f")
EOF
		case "$st" in
			ours)      say "      $(basename "$f"): [BigMig] main=$INI_MAIN  (already)"; continue ;;
			absent)    op=create ;;
			nosection) op=append ;;
			nomain)    op=insert ;;
			empty)     if [ "$wild" = 1 ]; then op=append; else op=replace; fi ;;
			other)     say "      ⚠ $(basename "$f") makes BigMig run '$v', not $INI_MAIN: the BigMig"
			           say "        updates install $INI_MAIN, so '$v' would not get them."
			           ini_ask || { say "        -> kept as it is"; continue; }
			           if [ "$wild" = 1 ]; then op=append; else op=replace; fi ;;
			*)         warn "$(basename "$f"): could not be read ($st): left alone"; continue ;;
		esac
		[ -n "$BACKUP_DIR" ] || backup_prepare
		if ini_write "$f" "$op" "$hl" "$ml" "$crlf" "$n"; then INI_CHANGED="$INI_CHANGED $(basename "$f")"
		else INI_FAILED="$INI_FAILED $(basename "$f")"; fi
	done 3<<EOF
$(ini_files)
EOF
	return 0
}

script_self_install() {
	[ "$SELF_INSTALL" = 1 ] || return 0
	local dest="$SCRIPT_HOME" theirs
	case "$dest" in "$FAT/Scripts/bigmig_update.sh") : ;; *) die "REFUSED: '$dest' is not this script's home" ;; esac
	case "$SELF_PATH" in *.sh) : ;; *) return 0 ;; esac          # run from a pipe: nothing to copy
	[ -f "$SELF_PATH" ] || return 0
	if [ -e "$dest" ]; then
		[ "$SELF_PATH" -ef "$dest" ] && return 0
		theirs=$(sed -n 's/^UPDATER_VERSION="\([0-9.]*\)".*/\1/p' "$dest" 2>/dev/null | head -n 1)
		if [ -n "$theirs" ] && ver_ge "$theirs" "$UPDATER_VERSION"; then
			say "[+] $dest is $theirs already: kept"; return 0
		fi
	fi
	say "[+] this script -> $dest"
	mkdir -p "$(dirname "$dest")" || { warn "cannot create $(dirname "$dest")"; return 0; }
	if [ -e "$dest" ]; then [ -n "$BACKUP_DIR" ] || backup_prepare; backup_one "$dest"; fi
	if cp "$SELF_PATH" "$dest.new" && mv -f "$dest.new" "$dest" && sync; then
		chmod +x "$dest" 2>/dev/null
		say "      installed $dest  (the OSD's Check Updates runs it from there)"
	else
		rm -f "$dest.new"; warn "could not copy this script to $dest"
	fi
	return 0
}
# notes - read-only, at the end: cores this did not update, the Kickstart, the Linux version.
notes() {
	local s k="" f r
	s=$(cores_elsewhere)        # the ones discovery found (and updated) are excluded by identity (-ef)
	if [ -n "$s" ]; then
		say ""
		say "⚠ These BigMig cores are outside the two folders this updates, and were NOT updated:"
		printf '%s\n' "$s" | sed 's/^/     /'
		say "  An old core does not work with the new firmware: remove them."
	fi
	shopt -s nocaseglob
	for f in "$GUEST_ROOT"/*.rom "$GUEST_ROOT"/*/*.rom; do
		[ -f "$f" ] && { k="$f"; break; }
	done
	shopt -u nocaseglob
	if [ -z "$k" ]; then
		say ""
		say "⚠ No Kickstart ROM was found under games/Amiga.  BigMig needs one, and it cannot be"
		say "  downloaded for you (it is copyrighted): copy yours to games/Amiga/Kickstart/ (an A1200"
		say "  Kickstart 3.x is the usual choice) and pick it in BigMig's OSD the first time."
	fi
	if [ "$(uname -s 2>/dev/null)" = Linux ]; then
		r=$(uname -r 2>/dev/null)
		case "$r" in
			5.15*|6.18*|'') : ;;
			*) say ""
			   say "⚠ This card runs Linux $r.  BigMig is validated on Linux 5.15 and 6.18; on this"
			   say "  one, anything odd is worth reporting." ;;
		esac
	fi
	return 0
}

launched_by_mister() {
	local pid="$PPID" n=0 comm
	while [ -n "$pid" ] && [ "$pid" -gt 1 ] 2>/dev/null && [ "$n" -lt 8 ]; do
		comm=$(cat "/proc/$pid/comm" 2>/dev/null) || return 1
		case "$comm" in MiSTer|MiSTer_*) return 0 ;; esac
		pid=$(sed 's/^.*) //' "/proc/$pid/stat" 2>/dev/null | awk '{print $2}')
		n=$((n+1))
	done
	return 1
}
console_ask() {
	local a=""
	if [ "$AUTO" = 1 ]; then say "$1 [Y/n] yes  (no keyboard here: the default answer)"; return 0; fi
	if ! read -r -t 600 -p "$1 [Y/n] " a; then say ""; return 1; fi
	case "$a" in ''|y|Y|yes|Yes|YES|s|S|si|Si|SI) return 0 ;; esac
	return 1
}
do_console() {
	CONSOLE=1
	[ "$AUTO" = 1 ] && exec 2>&1
	say "════════════════════════════════════════════════"
	say " BigMig installer and updater  ($UPDATER_VERSION)"
	say "════════════════════════════════════════════════"
	preflight
	manifest_load "${CHANNEL:-$(stamp_get channel 2>/dev/null || printf '%s' "$CHANNEL_DEFAULT")}"
	MANIFEST_LOADED=1
	LATEST=$(mf release.tag)
	local all n
	all=$(cores_found); n=$(printf '%s' "$all" | grep -c . || true)
	if [ "$n" -eq 0 ]; then
		local else_; else_=$(cores_elsewhere)
		if [ -n "$else_" ]; then
			say ""
			say "A BigMig core is on this card, but not where BigMig is installed (the card root or"
			say "_Computer/):"
			printf '%s\n' "$else_" | sed 's/^/    /'
			say "Move it to /media/fat/_Computer/ (or delete it) and run this again: a first install"
			say "beside it would leave an old core next to a new firmware, which does not work."
			say ""; say "BigMig: nothing changed (a core is in another folder)"
			exit 0
		fi
		say ""
		say "BigMig is not installed on this card.  This installs BigMig $LATEST:"
		say "  the core and its .txt -> $FRESH_CORE_DIR/  (the menu lists it under Computer)"
		say "  BigMig's own Main     -> $FAT/MiSTer_BigMig  (your MiSTer Main is not touched)"
		say "  the firmware          -> $FAT/linux/Emu68.img"
		say "  the guest disk        -> under $GUEST_ROOT/"
		say "  MiSTer.ini            -> the [BigMig] section: main=$INI_MAIN"
		say ""
		console_ask "Install BigMig $LATEST now?" || { say "Nothing was changed."; say "BigMig: nothing changed"; exit 0; }
		ALLOW_FRESH=1
		do_install
	fi
	if [ "$n" -gt 1 ]; then
		say ""
		say "This card has more than one BigMig core:"
		printf '%s\n' "$all" | sed 's/^/    /'
		say "An old core does not work with a new firmware, so they are all updated together."
		console_ask "Update all of them to BigMig $LATEST?" \
			|| { say "Nothing was changed.  Remove the cores you do not want, then run this again."
			     say "BigMig: nothing changed"; exit 0; }
		ALLOW_MULTI=1
	fi
	say ""
	check_compute
	say ""
	if [ "$STATUS" = current ]; then
		say "BigMig $LATEST is installed, and every file of it is the release's."
		ini_ensure
		script_self_install
		notes
		say ""
		if [ -n "$INI_FAILED" ]; then
			say "⚠ MiSTer.ini could not be updated ($INI_FAILED ): add  [BigMig]  and  main=$INI_MAIN  yourself."
			say "BigMig: up to date ($LATEST), MiSTer.ini NOT updated"
		else
			say "BigMig: up to date ($LATEST)"
		fi
		exit 0
	fi
	console_ask "Install BigMig $LATEST now?" || { say "Nothing was changed."; say "BigMig: nothing changed"; exit 0; }
	do_install
}

# ══ usage ════════════════════════════════════════════════════════════════════════════════════
usage() {
	cat <<EOF
bigmig_update.sh $UPDATER_VERSION (protocol $UPDATER_PROTO)

  (no arguments)       on a terminal (the MiSTer menu's Scripts entry, or ssh): the INSTALLER.
                       It shows what is on the card, asks once, and installs or updates BigMig —
                       from nothing, or finishing an install left half-done.
  --check              is there a newer release?  Read-only; writes only $RESULT.
                       exit 0 = up to date, 1 = update/repair available, 2 = error
  --install            download, verify and install the WHOLE set.  Refuses anything partial.
                       On a card with no BigMig core, the core goes to _Computer/.
  --channel <name>     stable (default) or beta.  Remembered in the stamp file after an install.
  --where              print what is installed and where, and exit.
  --version            print the updater version.

  The .txt beside the core is BigMig's: one BigMig published is replaced (backed up first); one
  somebody edited is replaced only if you answer yes (BIGMIG_TXT_REPLACE=yes|no answers without a
  terminal).  A release's guest HDF is saved beside the BigMig_Guest_*.hdf already under
  games/Amiga, under its own dated name, and never over an existing file.

  MiSTer.ini: only its [BigMig] section is ever written — main=MiSTer_BigMig, added when missing;
  another main= there is asked about (BIGMIG_INI_REPLACE=yes|no answers without a terminal).

⛔ This script never writes /media/fat/MiSTer (the generic Main every other core runs), never
   writes anything under linux/ except Emu68.img — linux/u-boot.txt is yours, and it is never
   opened — never installs half a set, and never runs anything a manifest names.
EOF
}

CHANNEL=""
MODE=""
while [ $# -gt 0 ]; do
	case "$1" in
		--check)   MODE=check ;;
		--install) MODE=install ;;
		--where)   MODE=where ;;
		--channel) shift; CHANNEL="${1:-}" ;;
		--version) printf '%s (protocol %s)\n' "$UPDATER_VERSION" "$UPDATER_PROTO"; exit 0 ;;
		-h|--help) usage; exit 0 ;;
		*) usage >&2; exit 2 ;;
	esac
	shift
done
[ "$MODE" = install ] && ALLOW_FRESH=1
case "${CHANNEL:-}" in
	''|stable|beta) : ;;
	*) die "unknown channel '$CHANNEL'" ;;
esac

case "$MODE" in
	check)   do_check ;;
	install) do_install ;;
	where)
		preflight
		say "card root : $FAT"
		say "stamp     : $STAMP $( [ -f "$STAMP" ] && printf '(present)' || printf '(absent)' )"
		discover_rbf 2>/dev/null && say "core      : $RBF_PATH  [$(sha_of "$RBF_PATH" | cut -c1-8)]"
		[ -f "${RBF_PATH%.rbf}.txt" ] \
			&& say ".txt      : ${RBF_PATH%.rbf}.txt  [$(sha_of "${RBF_PATH%.rbf}.txt" | cut -c1-8)]"
		for f in "$FAT/MiSTer_BigMig" "$FAT/linux/Emu68.img"; do
			[ -f "$f" ] && say "$(printf '%-10s' "$(basename "$f")"): $f  [$(sha_of "$f" | cut -c1-8)]"
		done
		guest_candidates | while IFS= read -r f; do
			say "guest HDF : $f  [$(sha_of "$f" | cut -c1-8)]"
		done
		exit 0 ;;
	'')
		if [ -t 0 ] && [ -t 1 ]; then do_console; fi
		if [ "$MENU_NOTTY" = 1 ] || launched_by_mister; then AUTO=1; do_console; fi
		usage >&2; exit 2 ;;
	*) usage >&2; exit 2 ;;
esac
