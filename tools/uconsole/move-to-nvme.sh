#!/bin/bash
# Move a running Pectin installation from the microSD card to the NVMe drive.
# Runs on the uConsole, in macOS, as an administrator:
#
#   sudo ./move-to-nvme.sh --check   Show what would happen and change nothing
#   sudo ./move-to-nvme.sh           ERASE the NVMe drive and copy macOS to it
#   sudo ./move-to-nvme.sh --grow    After starting from the NVMe: use all of its space
#
# The card is only read, so it still starts the uConsole afterwards. The copy gets new
# partition identifiers, and its BOOT/cmdline.txt names the new macOS partition.
#
# macOS runs during the copy. A snapshot keeps every file as it was at the start, because APFS
# does not reuse blocks that a snapshot holds. The start of the container is read first, right
# after the snapshot. What the snapshot does not cover, APFS's own tables, carries checksums, and
# fsck_apfs checks all of them at the end. It also corrects the records of free space, which belong
# to different moments in the copy. Nothing may write to the copy before that, so the partition
# table is written only after the data, and hides macOS until the check is done.
set -euo pipefail
export PATH=/usr/bin:/bin:/usr/sbin:/sbin LC_ALL=C
unset CDPATH

record=/private/var/db/pectin-move-snapshot
work=""
fail() { echo "error: $*" >&2; exit 1; }
field() { plutil -extract "$2" raw - <<<"$1" 2>/dev/null; }

# The partition map and the copy. Numbers are in bytes unless they say sectors.
tool() { /usr/bin/perl - "$@" <<'PERL'
use strict; use warnings; use Fcntl; use Compress::Zlib ();
use constant { SECTOR => 512, MIB => 1048576 };
my %type = (store => 'F89ABB7A-0FAE-4FDF-8BE8-25943763B01B', boot => 'C12A7328-F81F-11D2-BA4B-00A0C93EC93B',
            macos => '7C3457EF-0000-11AA-AA11-00306543ECAC', isc => '69646961-6700-11AA-AA11-00306543ECAC');
my $hidden = '0FC63DAF-8483-4772-8E79-3D69D8477DE4';   # Linux data, which macOS leaves alone
my @order = qw(store boot macos isc);
sub guid { my $h = $_[0]; $h =~ tr/-//d; my @b = unpack 'C*', pack 'H*', $h; pack 'C*', @b[3,2,1,0,5,4,7,6,8..15] }
sub text { my @b = unpack 'C*', $_[0]; uc sprintf '%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-'.('%02x'x6), @b[3,2,1,0,5,4,7,6,8..15] }
sub fresh { open my $r, '<', '/dev/urandom' or die; sysread($r, my $b, 16) == 16 or die;
    my @b = unpack 'C*', $b; $b[7] = $b[7] & 15 | 64; $b[8] = $b[8] & 63 | 128; pack 'C*', @b }
sub get { my ($f, $at, $n) = @_; my $out = ''; defined sysseek($f, $at, 0) or die "seek: $!\n";
    while (length $out < $n) { my $r = sysread $f, $out, $n - length $out, length $out; die "read at $at: ".($! || 'end')."\n" unless $r } $out }
sub put { my ($f, $at, $data) = @_; defined sysseek($f, $at, 0) or die "seek: $!\n"; my $done = 0;
    while ($done < length $data) { my $w = syswrite $f, $data, length($data) - $done, $done; die "write at $at: $!\n" unless $w; $done += $w } }
sub disk { my ($path, $mode) = @_; sysopen my $f, $path, $mode or die "$path: $!\n"; $f }
# The four partitions that Pectin's installer makes, in its order.
sub partitions { my ($f) = @_; my $h = get($f, SECTOR, SECTOR);
    substr($h, 0, 8) eq 'EFI PART' or die "no GUID partition table\n";
    my ($entries, $count, $width) = (unpack('Q<', substr $h, 72, 8), unpack 'L<2', substr $h, 80, 8);
    $count == 128 && $width == 128 or die "unexpected partition table\n";
    my $table = get($f, $entries * SECTOR, $count * $width); my @p;
    for (0 .. $count - 1) { my $e = substr $table, $_ * 128, 128; next if substr($e, 0, 16) eq "\0" x 16;
        my ($first, $last) = unpack 'Q<2', substr $e, 32, 16;
        push @p, { type => substr($e, 0, 16), id => substr($e, 16, 16), name => substr($e, 56, 72),
                   at => $first * SECTOR, size => ($last - $first + 1) * SECTOR } }
    @p == 4 or die "expected Pectin's four partitions, found ".@p."\n";
    for (0 .. 3) { $p[$_]{type} eq guid($type{$order[$_]}) or die "partition ".($_ + 1)." is not Pectin's $order[$_]\n";
        $p[$_]{at} % MIB == 0 && $p[$_]{size} % MIB == 0 or die "partition ".($_ + 1)." is not aligned\n" }
    @p }
# Same layout, with the last partition at the end of the larger drive, so that macOS can grow.
sub layout { my ($size, @p) = @_;
    my $end = int(($size - 33 * SECTOR) / MIB) * MIB; my @q = map { { %$_ } } @p;
    $q[3]{at} = $end - $q[3]{size}; $q[3]{at} >= $p[2]{at} + $p[2]{size} or die "the NVMe drive is too small\n"; @q }

my $action = shift;
if ($action eq 'show') { my ($source, $size) = @ARGV;
    my @p = partitions(disk($source, O_RDONLY)); layout($size, @p); print text($p[2]{id}), "\n" }
elsif ($action eq 'probe') { my $f = disk($ARGV[0], O_RDWR); get($f, 0, SECTOR) }
elsif ($action eq 'wipe') { my ($target, $size) = @ARGV; my $f = disk($target, O_RDWR);
    put($f, 0, "\0" x MIB); put($f, $size - MIB, "\0" x MIB) }
elsif ($action eq 'copy') { my ($source, $target, $size) = @ARGV; $| = 1;
    my ($in, $out) = (disk($source, O_RDONLY), disk($target, O_RDWR));
    my @p = partitions($in); my @q = layout($size, @p);
    my ($all, $done, $began, $shown) = (0, 0, time, 0); $all += $_->{size} for @p; my @sum;
    my $tell = sub { my ($what) = @_; return if time - $shown < 5; $shown = time;
        printf "\r%s %5.1f%% of %.0f GB, %d min ", $what, 100 * $done / $all, $all / 1e9, (time - $began) / 60 };
    # macOS and the key store first: they belong to the moment of the snapshot.
    for my $i (0, 2, 1, 3) { my $crc = Compress::Zlib::crc32('');
        for (my $o = 0; $o < $p[$i]{size}; $o += 8 * MIB) { my $n = $p[$i]{size} - $o; $n = 8 * MIB if $n > 8 * MIB;
            my $data = get($in, $p[$i]{at} + $o, $n); put($out, $q[$i]{at} + $o, $data);
            $crc = Compress::Zlib::crc32($data, $crc); $done += $n; $tell->('Copied') }
        $sum[$i] = $crc }
    print "\n"; ($done, $shown) = (0, 0);
    for my $i (0 .. 3) { my $crc = Compress::Zlib::crc32('');
        for (my $o = 0; $o < $q[$i]{size}; $o += 8 * MIB) { my $n = $q[$i]{size} - $o; $n = 8 * MIB if $n > 8 * MIB;
            $crc = Compress::Zlib::crc32(get($out, $q[$i]{at} + $o, $n), $crc); $done += $n; $tell->('Read back') }
        $crc == $sum[$i] or die "\nthe NVMe drive did not keep what was written to partition ".($i + 1)."\n" }
    print "\n" }
elsif ($action eq 'map') { my ($source, $target, $size, @ids) = @ARGV;   # with identifiers: show macOS
    my @q = layout($size, partitions(disk($source, O_RDONLY))); my $last = $size / SECTOR - 1; my $table = '';
    $q[$_]{id} = @ids ? guid($ids[$_]) : fresh() for 0 .. 3;
    unless (@ids) { $q[$_]{type} = guid($hidden) for 2, 3 }
    $table .= pack('a16 a16 Q< Q< Q< a72', $_->{type}, $_->{id}, $_->{at} / SECTOR, ($_->{at} + $_->{size}) / SECTOR - 1, 0, $_->{name}) for @q;
    $table .= "\0" x (128 * 128 - length $table); my $disk = fresh();
    my $header = sub { my ($here, $other, $entries) = @_;
        my $h = pack 'a8 L<4 Q<4 a16 Q< L<3', 'EFI PART', 0x10000, 92, 0, 0, $here, $other, 34, $last - 33, $disk, $entries, 128, 128, Compress::Zlib::crc32($table);
        substr($h, 16, 4) = pack 'L<', Compress::Zlib::crc32($h); $h . "\0" x (SECTOR - length $h) };
    my $mbr = "\0" x 446 . pack('H*', '00000200eeffffff') . pack('L<2', 1, $last > 0xffffffff ? 0xffffffff : $last);
    $mbr .= "\0" x (510 - length $mbr) . "\x55\xaa";
    my $out = disk($target, O_RDWR);
    put($out, ($last - 32) * SECTOR, $table . $header->($last, 1, $last - 32));
    put($out, 0, $mbr . $header->(1, $last, 2) . $table); print join(' ', map { text($_->{id}) } @q), "\n" }
else { die "unknown action\n" }
PERL
}

cleanup() {
    cd /
    [[ -z $work ]] || { diskutil unmount "$work/boot" >/dev/null 2>&1 || true; rmdir "$work/boot" "$work" 2>/dev/null || true; }
}

# Point the copied cmdline.txt at the new partition. $1: partition device, $2: old, $3: new identifier.
rename_root() {
    local line
    mkdir -p "$work/boot"
    diskutil mount nobrowse -mountPoint "$work/boot" "$1" >/dev/null
    line=$(cat "$work/boot/cmdline.txt")
    [[ $(grep -oi "root=PARTUUID=$2" <<<"$line" | wc -l) -eq 1 ]] || fail "unexpected BOOT/cmdline.txt on the copy"
    perl -pe 'BEGIN { ($old, $new) = splice @ARGV, 0, 2 } s/root=PARTUUID=\Q$old\E/root=PARTUUID=$new/i' "$2" "$3" \
        "$work/boot/cmdline.txt" > "$work/boot/cmdline.new"
    grep -q "root=PARTUUID=$3" "$work/boot/cmdline.new" || fail "could not change cmdline.txt on the copy"
    mv -f "$work/boot/cmdline.new" "$work/boot/cmdline.txt"
    sync
    diskutil unmount "$work/boot" >/dev/null
}

forget_snapshot() {
    [[ -s $record ]] || return 0
    tmutil deletelocalsnapshots "$(cat "$record")" >/dev/null 2>&1 || true
    rm -f "$record"
}

main() {
    local action=${1:-move} root store source source_info target="" target_info="" size disks d info old new answer boot ids
    [[ $# -le 1 && ( $action == move || $action == --check || $action == --grow ) ]] ||
        fail "usage: sudo $0 [--check | --grow]"
    [[ $EUID == 0 ]] || fail "run it with sudo"
    root=$(diskutil info -plist /)
    store=$(field "$root" APFSPhysicalStores.0.APFSPhysicalStore) || fail "cannot tell which drive macOS runs from"
    source=$(field "$(diskutil info -plist "$store")" ParentWholeDisk)
    source_info=$(diskutil info -plist "$source")

    if [[ $action == --grow ]]; then
        [[ $(field "$source_info" BusProtocol) == PCI-Express ]] || fail "macOS does not run from the NVMe drive"
        # The card and its copy share container identifiers, so diskutil could pick the wrong one.
        [[ $(diskutil list physical | grep -c 'Apple_APFS_ISC') -eq 1 ]] || fail "take out the microSD card first"
        forget_snapshot
        diskutil apfs resizeContainer "$store" 0
        return
    fi

    [[ $(field "$source_info" BusProtocol) == "Secure Digital" ]] || fail "macOS does not run from the microSD card"
    disks=$(diskutil list -plist physical)
    for ((d = 0; d < $(field "$disks" WholeDisks); d++)); do
        info=$(diskutil info -plist "$(field "$disks" "WholeDisks.$d")")
        [[ $(field "$info" BusProtocol) == PCI-Express ]] || continue
        [[ -z $target ]] || fail "there is more than one NVMe drive"
        target=$(field "$info" DeviceIdentifier)
        target_info=$info
    done
    [[ $target =~ ^disk[0-9]+$ && $target != "$source" ]] || fail "no NVMe drive found"
    size=$(field "$target_info" TotalSize)
    [[ $(field "$source_info" DeviceBlockSize) == 512 && $(field "$target_info" DeviceBlockSize) == 512 ]] ||
        fail "both drives need 512-byte blocks"
    old=$(tool show "/dev/r$source" "$size") || fail "cannot use the card in $source (see above)"
    # A mounted volume, such as Debian's boot partition, keeps the drive busy.
    diskutil unmountDisk "$target" >/dev/null || fail "a volume on $target is in use. Close what uses it."
    trap "diskutil mountDisk $target >/dev/null 2>&1 || true" EXIT
    tool probe "/dev/r$target" || fail "no write access to $target. Allow Full Disk Access for Terminal, or for remote users under Remote Login."

    echo "From: $source, $(field "$source_info" MediaName), $(($(field "$source_info" TotalSize) / 1000000000)) GB (stays as it is)"
    echo "To:   $target, $(field "$target_info" MediaName), $((size / 1000000000)) GB"
    echo
    echo "What is on the NVMe drive now:"
    diskutil list "$target" | sed 1d
    if [[ $action == --check ]]; then echo "Nothing was changed."; return; fi

    grep -q 'AC Power' <<<"$(pmset -g ps)" || fail "connect the charger first"
    echo
    echo "EVERYTHING on $target will be erased, including any other system on it."
    echo "A 128 GB card takes about half an hour. Quit your apps and do not use the uConsole meanwhile."
    read -r -p "Type ERASE $target to go on: " answer
    [[ $answer == "ERASE $target" ]] || fail "stopped, nothing was changed"

    work=$(mktemp -d /private/tmp/pectin-move.XXXXXX)
    trap cleanup EXIT
    trap 'echo; fail "interrupted. The NVMe drive cannot start; the card is unchanged."' INT TERM HUP
    caffeinate -dims -w $$ &
    diskutil unmountDisk force "$target" >/dev/null
    tool wipe "/dev/r$target" "$size"
    boot=$source"s2"
    [[ -z $(field "$(diskutil info -plist "$boot")" MountPoint) ]] || diskutil unmount "$boot" >/dev/null

    echo "==> Taking a snapshot"
    forget_snapshot
    info=$(tmutil localsnapshot) || fail "could not take a snapshot"
    info=$(grep -oE '[0-9]{4}-[0-9]{2}-[0-9]{2}-[0-9]{6}' <<<"$info" | head -1)
    [[ -n $info && $(tmutil listlocalsnapshots /System/Volumes/Data) == *"$info"* ]] || fail "the snapshot is missing"
    echo "$info" > "$record"
    sync
    echo "==> Copying"
    tool copy "/dev/r$source" "/dev/r$target" "$size"
    forget_snapshot

    echo "==> Making the copy startable"
    ids=$(tool map "/dev/r$source" "/dev/r$target" "$size")
    new=$(cut -d' ' -f3 <<<"$ids")
    for ((d = 0; d < 30; d++)); do
        [[ $(field "$(diskutil info -plist "${target}s3" 2>/dev/null)" DiskUUID) != "$new" ]] || break
        sleep 1
    done
    [[ $d -lt 30 ]] || { tool wipe "/dev/r$target" "$size"; fail "macOS did not accept the new partition table"; }
    echo "==> Checking the copied volumes"
    fsck_apfs -y "/dev/r${target}s3" >/dev/null || true
    if ! fsck_apfs -n "/dev/r${target}s3"; then
        tool wipe "/dev/r$target" "$size"
        fail "the copy is not consistent, so it was made unusable. The card is unchanged. Run this again with all apps closed."
    fi
    if ! ( rename_root "${target}s2" "$old" "$new" ); then
        diskutil unmount force "$work/boot" >/dev/null 2>&1 || true
        tool wipe "/dev/r$target" "$size"
        fail "could not finish the copy, so it was made unusable. The card is unchanged."
    fi
    # shellcheck disable=SC2086
    tool map "/dev/r$source" "/dev/r$target" "$size" $ids >/dev/null
    trap - INT TERM HUP

    cat <<DONE

Done. Now:
  1. Shut down the uConsole and take out the microSD card. With the card in, it starts from the card.
  2. Start it. macOS now runs from the NVMe drive.
  3. Run: sudo $0 --grow
Keep the card until you are happy with the NVMe drive. Do not use both at once: they are twins.
DONE
}

if [[ ${BASH_SOURCE[0]} == "$0" ]]; then main "$@"; fi
