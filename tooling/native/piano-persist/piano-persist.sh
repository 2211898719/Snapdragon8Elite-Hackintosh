#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Non-boot NVRAM, Bluetooth HID pairing, Wi-Fi known-networks, and hostname persistence for Xiaomi Pad 8 Pro (piano).
# Zero CLT stubs: uses only native macOS tools (/bin/sh, nvram, scutil, plutil, PlistBuddy, perl, launchctl, pgrep, killall).
set -u
export PATH="/usr/sbin:/sbin:/usr/bin:/bin:/usr/libexec"
umask 077

PERSIST_PLIST="/Library/Preferences/piano-nvram-persist.plist"
PERSIST_BAK="/Library/Preferences/piano-nvram-persist.plist.bak"
PERSIST_MIRROR="/private/var/db/piano-nvram-persist.plist"
STATE_DIR="/private/var/db/piano-persist"
BASELINE_FILE="$STATE_DIR/nvram-boot.txt"
SESSION_FILE="$STATE_DIR/session"
CLOCK_FILE="/private/var/db/piano-clock"
# The session marker lives in the root-only 0700 state directory: world-writable /tmp would let an unprivileged
# process pre-plant a symlink here and clobber an arbitrary root-owned file on the write below.
BT_KICK_MARKER="$STATE_DIR/bt-kicked"
# A generic local default. Override PIANO_DEFAULT_HOSTNAME in a private launchd
# environment when an owner wants a different name.
DEFAULT_HOSTNAME="${PIANO_DEFAULT_HOSTNAME:-piano}"

say() {
    printf 'piano-persist: %s\n' "$*"
}

/bin/mkdir -p "$STATE_DIR" "/Library/Preferences" "/private/var/db" || exit 1
/bin/chmod 700 "$STATE_DIR" || true

valid_plist() {
    [ -s "$1" ] && /usr/bin/plutil -lint "$1" >/dev/null 2>&1
}

atomic_install() {
    src="$1"
    dst="$2"
    mode="$3"
    dst_dir=$(dirname "$dst")
    dst_base=$(basename "$dst")
    tmp="$dst_dir/.${dst_base}.tmp.$$"
    /bin/mkdir -p "$dst_dir" || return 1
    /bin/cp -p "$src" "$tmp" || { /bin/rm -f "$tmp"; return 1; }
    /usr/sbin/chown root:wheel "$tmp" >/dev/null 2>&1 || true
    /bin/chmod "$mode" "$tmp" || { /bin/rm -f "$tmp"; return 1; }
    /bin/mv -f "$tmp" "$dst" || { /bin/rm -f "$tmp"; return 1; }
    return 0
}

capture_nvram() {
    out="$1"
    tmp="${out}.tmp.$$"
    dump=$(/usr/sbin/nvram -p 2>/dev/null) || return 1
    [ -n "$dump" ] || return 1
    printf '%s\n' "$dump" > "$tmp" && /bin/mv -f "$tmp" "$out"
}

pick_source_plist() {
    for cand in "$PERSIST_PLIST" "$PERSIST_BAK" "$PERSIST_MIRROR"; do
        if valid_plist "$cand"; then
            printf '%s\n' "$cand"
            return 0
        fi
    done
    return 1
}

restore_from_persist() {
    src_plist="$1"
    cur_file="$STATE_DIR/nvram-cur.$$.txt"
    todo_file="$STATE_DIR/nvram-todo.$$.txt"
    files_dir="$STATE_DIR/files-restore.$$"
    one_file="$STATE_DIR/one.$$.txt"
    /bin/rm -rf "$files_dir"
    /bin/mkdir -p "$files_dir"

    if ! capture_nvram "$cur_file"; then
        /bin/rm -rf "$cur_file" "$todo_file" "$files_dir" "$one_file"
        return 1
    fi

    /usr/bin/perl - "$src_plist" "$cur_file" "$todo_file" "$files_dir" <<'PERL_RESTORE'
use strict;
use warnings;

my ($plist_path, $cur_path, $todo_path, $files_dir) = @ARGV;

sub xml_unescape {
    my ($s) = @_;
    $s =~ s/&lt;/</g;
    $s =~ s/&gt;/>/g;
    $s =~ s/&quot;/"/g;
    $s =~ s/&apos;/'/g;
    $s =~ s/&amp;/&/g;
    return $s;
}

sub b64_dec {
    my ($s) = @_;
    $s =~ tr|A-Za-z0-9+/||cd;
    my %map;
    my @chars = ('A'..'Z', 'a'..'z', '0'..'9', '+', '/');
    for my $i (0..$#chars) { $map{$chars[$i]} = $i; }
    my $bits = '';
    for my $ch (split //, $s) {
        $bits .= sprintf('%06b', $map{$ch});
    }
    my $rem = length($bits) % 8;
    $bits = substr($bits, 0, length($bits) - $rem) if $rem;
    return pack('B*', $bits);
}

sub is_excluded_key {
    my ($k) = @_;
    return 1 if $k eq 'boot-args' || $k eq 'aapl,panic-info' || $k =~ /^panicmedic/;
    return 1 if $k =~ /(?:^|:)(?:MLB|ROM)$/;
    return 0;
}

sub is_bt_key {
    my ($k) = @_;
    return $k =~ /(?:^|:)bluetooth/i ? 1 : 0;
}

my %current;
open my $cfh, '<', $cur_path or die "open $cur_path: $!";
while (my $line = <$cfh>) {
    chomp $line;
    next unless $line =~ /\t/;
    my ($k, $v) = split /\t/, $line, 2;
    $current{$k} = $v if defined $k && $k ne '';
}
close $cfh;

open my $pfh, '<', $plist_path or die "open $plist_path: $!";
local $/;
my $xml = <$pfh>;
close $pfh;

my %nvram_saved;
if ($xml =~ m{<key>Nvram</key>\s*<dict>(.*?)</dict>}s) {
    my $body = $1;
    while ($body =~ m{<key>(.*?)</key>\s*<string>(.*?)</string>}sg) {
        my $k = xml_unescape($1);
        my $v = xml_unescape($2);
        $nvram_saved{$k} = $v;
    }
}

open my $tfh, '>', $todo_path or die "open $todo_path: $!";
for my $k (sort keys %nvram_saved) {
    next if is_excluded_key($k);
    next if exists $current{$k};
    my $bt = is_bt_key($k);
    print {$tfh} "$bt\t$k\t$nvram_saved{$k}\n";
}
close $tfh;

if ($xml =~ m{<key>PreservedFiles</key>\s*<dict>(.*?)</dict>}s) {
    my $body = $1;
    my $idx = 0;
    while ($body =~ m{<key>(.*?)</key>\s*<data>(.*?)</data>}sg) {
        my $target = xml_unescape($1);
        my $raw = b64_dec($2);
        my $allowed = (
            $target eq '/Library/Preferences/com.apple.Bluetooth.plist' ||
            $target =~ m{^/Library/Preferences/ByHost/com\.apple\.Bluetooth\.[A-Za-z0-9._-]+\.plist$} ||
            $target eq '/Library/Preferences/SystemConfiguration/com.apple.wifi.known-networks.plist'
        );
        next unless $allowed && length($raw) > 0;
        my $is_bt = ($target =~ m{/com\.apple\.Bluetooth}) ? 1 : 0;
        my $out_f = "$files_dir/item_$idx";
        open my $ofh, '>:raw', $out_f or next;
        print {$ofh} $raw;
        close $ofh;
        open my $mfh, '>>', "$files_dir/manifest.txt" or next;
        print {$mfh} "$is_bt\t$target\t$out_f\n";
        close $mfh;
        $idx++;
    }
}
PERL_RESTORE

    restored=0
    refused=""
    bt_restored=0

    while IFS= read -r entry; do
        [ -n "$entry" ] || continue
        is_bt=${entry%%	*}
        kv=${entry#*	}
        k=${kv%%	*}
        printf '%s\n' "$kv" > "$one_file"
        if /usr/sbin/nvram -f "$one_file" >/dev/null 2>&1; then
            restored=$((restored + 1))
            [ "$is_bt" = "1" ] && bt_restored=$((bt_restored + 1))
        else
            refused="$refused $k"
        fi
    done < "$todo_file"

    if [ -s "$files_dir/manifest.txt" ]; then
        while IFS= read -r fentry; do
            [ -n "$fentry" ] || continue
            is_bt=${fentry%%	*}
            rest=${fentry#*	}
            target=${rest%%	*}
            src_f=${rest#*	}
            if [ ! -s "$target" ] && valid_plist "$src_f"; then
                if atomic_install "$src_f" "$target" 0644; then
                    restored=$((restored + 1))
                    [ "$is_bt" = "1" ] && bt_restored=$((bt_restored + 1))
                    say "restored absent plist $target"
                fi
            fi
        done < "$files_dir/manifest.txt"
    fi

    /bin/rm -rf "$cur_file" "$todo_file" "$files_dir" "$one_file"

    if [ "$restored" -gt 0 ] || [ -n "$refused" ]; then
        say "restored $restored item(s) from $src_plist${refused:+; refused:$refused}"
    fi

    if [ "$bt_restored" -gt 0 ]; then
        kicked_session=""
        [ -f "$BT_KICK_MARKER" ] && kicked_session=$(/bin/cat "$BT_KICK_MARKER" 2>/dev/null || true)
        if [ "$kicked_session" != "$session" ]; then
            if /usr/bin/pgrep -x bluetoothd >/dev/null 2>&1; then
                printf '%s\n' "$session" > "$BT_KICK_MARKER"
                /bin/chmod 0600 "$BT_KICK_MARKER" >/dev/null 2>&1 || true
                /bin/launchctl kickstart -k system/com.apple.bluetoothd >/dev/null 2>&1 || \
                    /usr/bin/killall -HUP bluetoothd >/dev/null 2>&1 || true
                say "kickstarted bluetoothd once for restored Bluetooth pairing state"
            fi
        fi
    fi
    return 0
}

ensure_hostname() {
    cname=$(/usr/sbin/scutil --get ComputerName 2>&1)
    cst=$?
    need_cname=0
    if [ "$cst" -ne 0 ]; then
        case "$cname" in
            *"not set"*) need_cname=1 ;;
        esac
    elif [ -z "$(printf '%s' "$cname" | /usr/bin/tr -d '[:space:]')" ]; then
        need_cname=1
    fi
    if [ "$need_cname" -eq 1 ]; then
        if /usr/sbin/scutil --set ComputerName "$DEFAULT_HOSTNAME" >/dev/null 2>&1; then
            say "initialized ComputerName=$DEFAULT_HOSTNAME"
        fi
    fi

    lname=$(/usr/sbin/scutil --get LocalHostName 2>&1)
    lst=$?
    need_lname=0
    if [ "$lst" -ne 0 ]; then
        case "$lname" in
            *"not set"*) need_lname=1 ;;
        esac
    elif [ -z "$(printf '%s' "$lname" | /usr/bin/tr -d '[:space:]')" ]; then
        need_lname=1
    fi
    if [ "$need_lname" -eq 1 ]; then
        if /usr/sbin/scutil --set LocalHostName "$DEFAULT_HOSTNAME" >/dev/null 2>&1; then
            say "initialized LocalHostName=$DEFAULT_HOSTNAME"
        fi
    fi
}

save() {
    cur_file="$STATE_DIR/nvram-save.$$.txt"
    tmp_plist="/Library/Preferences/.piano-nvram-persist.plist.new.$$"
    if ! capture_nvram "$cur_file"; then
        /bin/rm -f "$cur_file"
        return 1
    fi

    if ! /usr/bin/perl - "$cur_file" "$BASELINE_FILE" "$tmp_plist" "$session" <<'PERL_SAVE'
use strict;
use warnings;

my ($cur_path, $base_path, $out_path, $session) = @ARGV;

sub xml_escape {
    my ($s) = @_;
    $s =~ s/&/&amp;/g;
    $s =~ s/</&lt;/g;
    $s =~ s/>/&gt;/g;
    return $s;
}

sub b64_enc {
    my ($data) = @_;
    my @A = ('A'..'Z', 'a'..'z', '0'..'9', '+', '/');
    my $bits = unpack('B*', $data);
    my $pad = (3 - (length($data) % 3)) % 3;
    $bits .= '0' x (6 - (length($bits) % 6)) if length($bits) % 6;
    my $out = '';
    for (my $i = 0; $i < length($bits); $i += 6) {
        $out .= $A[oct('0b' . substr($bits, $i, 6))];
    }
    $out .= '=' x $pad;
    $out =~ s/(.{1,76})/$1\n/g;
    return $out;
}

sub is_excluded_key {
    my ($k) = @_;
    return 1 if $k eq 'boot-args' || $k eq 'aapl,panic-info' || $k =~ /^panicmedic/;
    return 1 if $k =~ /(?:^|:)(?:MLB|ROM)$/;
    return 0;
}

sub is_bt_key {
    my ($k) = @_;
    return $k =~ /(?:^|:)bluetooth/i ? 1 : 0;
}

my %baseline;
if (open my $bfh, '<', $base_path) {
    while (my $line = <$bfh>) {
        chomp $line;
        next unless $line =~ /\t/;
        my ($k, $v) = split /\t/, $line, 2;
        $baseline{$k} = 1 if defined $k && $k ne '';
    }
    close $bfh;
}

my %keep_nvram;
open my $cfh, '<', $cur_path or die "open $cur_path: $!";
while (my $line = <$cfh>) {
    chomp $line;
    next unless $line =~ /\t/;
    my ($k, $v) = split /\t/, $line, 2;
    next unless defined $k && $k ne '';
    next if is_excluded_key($k);
    # Always capture Bluetooth NVRAM keys even if populated before piano-persist started.
    if (is_bt_key($k) || !exists $baseline{$k}) {
        $keep_nvram{$k} = defined($v) ? $v : '';
    }
}
close $cfh;

my @candidates = (
    '/Library/Preferences/com.apple.Bluetooth.plist',
    glob('/Library/Preferences/ByHost/com.apple.Bluetooth.*.plist'),
    '/Library/Preferences/SystemConfiguration/com.apple.wifi.known-networks.plist',
);
my %files;
for my $path (@candidates) {
    next unless -f $path && -s $path;
    my $rc;
    {
        open my $oldout, '>&', \*STDOUT;
        open my $olderr, '>&', \*STDERR;
        open STDOUT, '>', '/dev/null';
        open STDERR, '>', '/dev/null';
        $rc = system('/usr/bin/plutil', '-lint', $path);
        open STDOUT, '>&', $oldout;
        open STDERR, '>&', $olderr;
    }
    next unless $rc == 0;
    if (open my $fh, '<:raw', $path) {
        local $/;
        my $raw = <$fh>;
        close $fh;
        $files{$path} = $raw if defined $raw && length($raw) > 0;
    }
}

open my $ofh, '>', $out_path or die "open $out_path: $!";
print {$ofh} qq{<?xml version="1.0" encoding="UTF-8"?>\n};
print {$ofh} qq{<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">\n};
print {$ofh} qq{<plist version="1.0">\n<dict>\n};
print {$ofh} qq{  <key>Version</key>\n  <integer>1</integer>\n};
print {$ofh} qq{  <key>BootSessionUUID</key>\n  <string>} . xml_escape($session) . qq{</string>\n};
print {$ofh} qq{  <key>Nvram</key>\n  <dict>\n};
for my $k (sort keys %keep_nvram) {
    print {$ofh} qq{    <key>} . xml_escape($k) . qq{</key>\n};
    print {$ofh} qq{    <string>} . xml_escape($keep_nvram{$k}) . qq{</string>\n};
}
print {$ofh} qq{  </dict>\n};
print {$ofh} qq{  <key>PreservedFiles</key>\n  <dict>\n};
for my $path (sort keys %files) {
    print {$ofh} qq{    <key>} . xml_escape($path) . qq{</key>\n};
    print {$ofh} qq{    <data>\n} . b64_enc($files{$path}) . qq{    </data>\n};
}
print {$ofh} qq{  </dict>\n</dict>\n</plist>\n};
close $ofh;
PERL_SAVE
    then
        /bin/rm -f "$cur_file" "$tmp_plist"
        return 1
    fi
    /bin/rm -f "$cur_file"

    if ! valid_plist "$tmp_plist"; then
        /bin/rm -f "$tmp_plist"
        return 1
    fi

    if /usr/bin/cmp -s "$tmp_plist" "$PERSIST_PLIST" 2>/dev/null; then
        /bin/rm -f "$tmp_plist"
        [ -f "$PERSIST_BAK" ] || atomic_install "$PERSIST_PLIST" "$PERSIST_BAK" 0600 || true
        [ -f "$PERSIST_MIRROR" ] || atomic_install "$PERSIST_PLIST" "$PERSIST_MIRROR" 0600 || true
        return 0
    fi

    if valid_plist "$PERSIST_PLIST"; then
        atomic_install "$PERSIST_PLIST" "$PERSIST_BAK" 0600 || true
    fi
    if ! atomic_install "$tmp_plist" "$PERSIST_PLIST" 0600; then
        /bin/rm -f "$tmp_plist"
        return 1
    fi
    /bin/rm -f "$tmp_plist"
    atomic_install "$PERSIST_PLIST" "$PERSIST_MIRROR" 0600 || true
    return 0
}

session=$(/usr/sbin/sysctl -n kern.bootsessionuuid 2>/dev/null || printf 'unknown')
prev_session=$(/bin/cat "$SESSION_FILE" 2>/dev/null || true)

if [ "$session" != "$prev_session" ]; then
    if ! capture_nvram "$BASELINE_FILE"; then
        say "could not capture boot NVRAM baseline"
        exit 1
    fi
    if src_plist=$(pick_source_plist); then
        restore_from_persist "$src_plist" || say "partial restore failure from $src_plist"
    fi
    printf '%s\n' "$session" > "${SESSION_FILE}.tmp.$$" && /bin/mv -f "${SESSION_FILE}.tmp.$$" "$SESSION_FILE"
fi

ensure_hostname
save || say "could not save persistent state"

trap 'save || say "could not save persistent state"; /usr/bin/touch "$CLOCK_FILE" >/dev/null 2>&1 || true; exit 0' TERM INT HUP
/usr/bin/touch "$CLOCK_FILE" >/dev/null 2>&1 || true

ticks=0
while :; do
    /bin/sleep 30 &
    wait $! || true
    save || say "could not save persistent state"
    ticks=$((ticks + 1))
    if [ "$ticks" -ge 20 ]; then
        /usr/bin/touch "$CLOCK_FILE" >/dev/null 2>&1 || true
        ticks=0
    fi
done
