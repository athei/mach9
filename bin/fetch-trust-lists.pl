#!/usr/bin/perl
# fetch-trust-lists.pl <cache-dir> <certs-dir> <record>: download Microsoft's
# current root list (authroot.stl) and disallowed list (disallowedcert.stl)
# and the certificates of the roots on the root list, check them, and write
# what Wine's crypt32 imports into <certs-dir> (share/wine/certs):
#
#   authroot.stl        the root list as Microsoft signed it; its entries give
#                       each root the usages Windows trusts it for and the
#                       times it is disabled or stops trusting what it issues
#   disallowedcert.stl  the disallowed list as Microsoft signed it: the
#                       signature hashes of certificates no chain may use
#   authroot.p7c        the roots of the root list, as a PKCS #7 bundle
#
# <record> gets one line per list with its sequence number and the time it
# took effect, so a bundle says which lists it shipped.
#
# Checks, each of which exits with an error:
#   - each list is a CTL with the usage of its kind, signed by a certificate
#     for root list signing that chains to one of the Microsoft roots in
#     ANCHORS alone, not to roots openssl or the environment trusts
#     (verify_signed);
#   - each list's sequence number is not lower than that of the list of its
#     kind the cache took before: an older list would be a rollback;
#   - each root certificate's SHA-1 is the one its entry names.
#
# The server has no certificate for its name, so the downloads are plain
# HTTP, which the checks make safe.
#
# Downloads go to <cache-dir>/trust-lists: the cabinets with the server's
# time of their last change, so the next run asks the server whether they
# changed since and downloads them only then, and the certificates and
# anchors under their SHA-1, which they are checked against, so a certificate
# is downloaded once. A download that fails, or a server that cannot be
# reached to confirm the cached lists, is an error; nothing falls back to an
# older copy. So the lists are current whether the cache is empty, stale or
# restored from another machine, as in CI: the cache only saves downloads.
#
# fetch-trust-lists.pl --self-test <cache-dir> <certs-dir>: after a fetch
# into <certs-dir>, check that a second fetch takes everything from the cache
# and writes the same files, and that the checks reject a list with one byte
# changed, a certificate under another SHA-1, a list signed under a root that
# SSL_CERT_DIR and SSL_CERT_FILE trust, a list whose signer is not for root
# list signing and a list older than the cached one.
#
# curl, tar (bsdtar, which reads cabinets) and openssl from PATH; LibreSSL,
# which macOS ships, and OpenSSL 3 both work.
use strict;
use warnings;
use Digest::SHA qw(sha1_hex sha256_hex);
use File::Path qw(make_path);
use File::Temp qw(tempdir);
use MIME::Base64 qw(encode_base64);
use Time::Local qw(timegm);

my $BASE = 'http://ctldl.windowsupdate.com/msdownload/update/v3/static/trustedr/en';

# The roots a list's signer has to chain to, by SHA-1, with their SHA-256.
my %ANCHORS = (
    '3B1EFD3A66EA28B16697394703A72CA340A05BD5' =>   # Microsoft Root Certificate Authority 2010
        'df545bf919a2439c36983b54cdfc903dfa4f37d3996d8d84b4c31eec6f3c163e',
    '8F43288AD272F3103B6FB1428485EA3014C0BCFE' =>   # Microsoft Root Certificate Authority 2011
        '847df6a78497943f27fc72eb93f9a637320a02b561d0a91b09e87a7807ed7c61',
);

# The Microsoft roots Wine's crypt32 adds itself (add_ms_root_certs). Windows
# ships them in its own store, outside the root list's properties, some of
# which disable them; authroot.p7c leaves them out so they stay as Wine adds
# them.
my %WINE_BUILTIN = map { $_ => 1 } qw(
    7F88CD7223F3C813818C994614A89C99FA3B5247
    A43489159A520F0D93D032CCAF37E7FE20A8B419
    CDD4EEAE6000AC7F40C3802C171E30148030C072
    3B1EFD3A66EA28B16697394703A72CA340A05BD5
    8F43288AD272F3103B6FB1428485EA3014C0BCFE
);

my %LISTS = (
    authroot => { cab => 'authrootstl.cab', stl => 'authroot.stl',
                  usage => '1.3.6.1.4.1.311.10.3.9' },
    disallowed => { cab => 'disallowedcertstl.cab', stl => 'disallowedcert.stl',
                    usage => '1.3.6.1.4.1.311.10.3.30' },
);

# The usage a list's signer must have: szOID_ROOT_LIST_SIGNER. Microsoft's
# "Microsoft Certificate Trust List Publisher" signs both lists with it.
my $ROOT_LIST_SIGNER = '1.3.6.1.4.1.311.10.3.9';

sub slurp {
    my ($path) = @_;
    open my $fh, '<:raw', $path or die "fetch-trust-lists.pl: $path: $!\n";
    local $/;
    my $d = <$fh>;
    close $fh;
    return $d;
}
sub spew {
    my ($path, $d) = @_;
    open my $fh, '>:raw', "$path.new" or die "fetch-trust-lists.pl: $path: $!\n";
    print $fh $d or die "fetch-trust-lists.pl: $path: $!\n";
    close $fh or die "fetch-trust-lists.pl: $path: $!\n";
    rename "$path.new", $path or die "fetch-trust-lists.pl: $path: $!\n";
}

my $tmp = tempdir(CLEANUP => 1);
my $downloads = 0;

# Runs a command with its output in a log, whose last line log_tail gives;
# returns its exit status.
sub run_quiet {
    open my $saved_out, '>&', \*STDOUT or die;
    open my $saved_err, '>&', \*STDERR or die;
    open STDOUT, '>', "$tmp/run.log" or die;
    open STDERR, '>&', \*STDOUT or die;
    my $status = system(@_);
    open STDOUT, '>&', $saved_out or die;
    open STDERR, '>&', $saved_err or die;
    return $status;
}

# The last line of the log of the last run_quiet.
sub log_tail {
    my @lines = grep { /\S/ } split /\n/, slurp("$tmp/run.log");
    return @lines ? $lines[-1] : 'no output';
}

# Downloads <url> to <path>, which gets the server's Last-Modified time. When
# <path> exists, asks for the file only if it changed since then, and keeps
# <path> when the server answers 304. Returns whether it downloaded.
sub download {
    my ($url, $path) = @_;
    my @since = -s $path ? ('-z', $path) : ();
    unlink "$tmp/download";
    open my $curl, '-|', 'curl', '-sS', '-f', '-R', '--retry', '5', '--connect-timeout', '30',
        '--max-time', '120', '-w', '%{http_code}', @since, '-o', "$tmp/download", $url
        or die "fetch-trust-lists.pl: curl: $!\n";
    my $code = <$curl> // '';
    close $curl;
    die "fetch-trust-lists.pl: cannot download $url (curl exit " . ($? >> 8) . ", HTTP $code)\n"
        if $?;
    return 0 if $code eq '304';
    die "fetch-trust-lists.pl: $url: HTTP $code\n" unless $code eq '200' && -s "$tmp/download";
    rename "$tmp/download", $path or die "fetch-trust-lists.pl: $path: $!\n";
    $downloads++;
    return 1;
}

# DER: (tag, offset of the contents, length of the contents) of the TLV at
# $pos (der_at), the offsets of the TLVs inside it (children), its contents
# (content) and the whole TLV (der_raw).
sub der_at {
    my ($d, $pos) = @_;
    die "fetch-trust-lists.pl: truncated DER\n" if $pos + 2 > length $d;
    my $tag = ord substr $d, $pos, 1;
    my $len = ord substr $d, $pos + 1, 1;
    my $hdr = 2;
    if ($len & 0x80) {
        my $n = $len & 0x7f;
        die "fetch-trust-lists.pl: bad DER length\n" if $n < 1 || $n > 4;
        $len = 0;
        $len = ($len << 8) | ord substr $d, $pos + 2 + $_, 1 for 0 .. $n - 1;
        $hdr += $n;
    }
    die "fetch-trust-lists.pl: truncated DER\n" if $pos + $hdr + $len > length $d;
    return ($tag, $pos + $hdr, $len);
}
sub children {
    my ($d, $pos) = @_;
    my (undef, $start, $len) = der_at($d, $pos);
    my @c;
    for (my $p = $start; $p < $start + $len;) {
        push @c, $p;
        my (undef, $s, $l) = der_at($d, $p);
        $p = $s + $l;
    }
    return @c;
}
sub content { my (undef, $s, $l) = der_at(@_); return substr $_[0], $s, $l; }
sub oid_str {
    my @v = unpack 'C*', $_[0];
    my $first = shift @v;
    my @arc = (int($first / 40), $first % 40);
    my $n = 0;
    for my $x (@v) {
        $n = ($n << 7) | ($x & 0x7f);
        unless ($x & 0x80) { push @arc, $n; $n = 0; }
    }
    return join '.', @arc;
}
sub tlv {
    my ($tag, $c) = @_;
    my $n = length $c;
    my $len = '';
    if ($n < 0x80) { $len = chr $n; }
    else { while ($n) { $len = chr($n & 0xff) . $len; $n >>= 8; } $len = chr(0x80 | length $len) . $len; }
    return chr($tag) . $len . $c;
}
# The OBJECT IDENTIFIER TLV of the dotted <oid>.
sub oid_tlv {
    my ($a, $b, @rest) = split /\./, $_[0];
    my $c = chr(40 * $a + $b);
    for my $n (@rest) {
        my $enc = chr($n & 0x7f);
        $enc = chr(0x80 | ($n & 0x7f)) . $enc while ($n >>= 7);
        $c .= $enc;
    }
    return tlv(0x06, $c);
}

# The extended key usages in the extension of the certificate <c>.
sub cert_ekus {
    my ($c) = @_;
    my ($tbs) = children($c, 0);
    for my $f (children($c, $tbs)) {
        next unless (der_at($c, $f))[0] == 0xa3;
        for my $ext (children($c, (children($c, $f))[0])) {
            my @e = children($c, $ext);
            next unless oid_str(content($c, $e[0])) eq '2.5.29.37';
            my $value = content($c, $e[-1]);
            return map { oid_str(content($value, $_)) } children($value, 0);
        }
    }
    return ();
}

# The CertificateTrustList in a signed CTL: its subject usages, sequence
# number, thisUpdate and the identifiers of its subjects.
sub parse_ctl {
    my ($d) = @_;
    my @ci = children($d, 0);
    die "fetch-trust-lists.pl: not a signed message\n"
        unless oid_str(content($d, $ci[0])) eq '1.2.840.113549.1.7.2';
    my ($sd) = children($d, $ci[1]);
    my @encap = children($d, (children($d, $sd))[2]);
    die "fetch-trust-lists.pl: not a CTL\n"
        unless oid_str(content($d, $encap[0])) eq '1.3.6.1.4.1.311.10.1';
    my ($ctl) = children($d, $encap[1]);
    my %info = (subjects => []);
    for my $f (children($d, $ctl)) {
        my ($tag) = der_at($d, $f);
        if ($tag == 0x30 && !$info{usages}) {
            $info{usages} = [map { oid_str(content($d, $_)) } children($d, $f)];
        } elsif ($tag == 0x02) {
            $info{sequence} = uc unpack 'H*', content($d, $f);
        } elsif (($tag == 0x17 || $tag == 0x18) && !$info{this_update}) {
            $info{this_update} = content($d, $f);
        } elsif ($tag == 0x30) {
            my @s = children($d, $f);
            next unless @s && (der_at($d, $s[0]))[0] == 0x30;
            my @first = children($d, $s[0]);
            next unless (der_at($d, $first[0]))[0] == 0x04;
            push @{$info{subjects}}, map { uc unpack 'H*', content($d, (children($d, $_))[0]) } @s;
        }
    }
    die "fetch-trust-lists.pl: CTL without usage or thisUpdate\n"
        unless $info{usages} && $info{this_update};
    return \%info;
}

# The UTCTime or GeneralizedTime <t> (whole seconds, Z) as YYYYMMDDhhmmss.
sub full_time {
    my ($t) = @_;
    $t = (substr($t, 0, 2) < 50 ? '20' : '19') . $t if length $t == 13;
    die "the time $t is not YYYYMMDDhhmmssZ\n" unless $t =~ /^(\d{14})Z$/;
    return $1;
}
# The same as seconds since the epoch.
sub epoch {
    my ($y, $mo, $d, $h, $mi, $s) = unpack 'A4 A2 A2 A2 A2 A2', full_time($_[0]);
    return timegm($s, $mi, $h, $d, $mo - 1, $y);
}

sub pem { return "-----BEGIN CERTIFICATE-----\n" . encode_base64($_[0]) . "-----END CERTIFICATE-----\n"; }
sub der_raw { my (undef, $s, $l) = der_at(@_); return substr $_[0], $_[1], $s - $_[1] + $l; }

my %DIGESTS = (
    '1.3.14.3.2.26' => ['sha1', \&Digest::SHA::sha1],
    '2.16.840.1.101.3.4.2.1' => ['sha256', \&Digest::SHA::sha256],
    '2.16.840.1.101.3.4.2.2' => ['sha384', \&Digest::SHA::sha384],
    '2.16.840.1.101.3.4.2.3' => ['sha512', \&Digest::SHA::sha512],
);

# Whether openssl verify has -no-CAstore (OpenSSL 3 and later; LibreSSL has
# no store to turn off).
my $no_ca_store;
sub no_ca_store {
    unless (defined $no_ca_store) {
        run_quiet('openssl', 'verify', '-help');
        $no_ca_store = slurp("$tmp/run.log") =~ /-no-CAstore\b/ ? 1 : 0;
    }
    return $no_ca_store ? ('-no-CAstore') : ();
}

# Verifies the PKCS #7 signature of the CTL in <d> as Windows does: the
# message digest attribute is the digest of the CTL's contents octets, the
# signed attributes verify with the signer's key, the signer is for root
# list signing, and it chains to the roots in <anchors> at <attime>, the
# list's thisUpdate: a list stays current after the short-lived certificate
# that signed it expires. openssl smime -verify cannot do it, as LibreSSL
# digests a content that is not an OCTET STRING differently. The anchors are
# the only roots openssl verify trusts: an empty -CApath and -no-CAstore keep
# out the default certificate directory and store, and SSL_CERT_FILE and
# SSL_CERT_DIR are unset for it. openssl verify cannot ask for a usage that
# is not one of its own purposes, so the signer's is read here. Dies with
# the error.
sub verify_signed {
    my ($d, $anchors, $attime) = @_;
    my @ci = children($d, 0);
    my ($sd) = children($d, $ci[1]);
    my @sd = children($d, $sd);
    my @encap = children($d, $sd[2]);
    my ($ctl) = children($d, $encap[1]);
    my (undef, $cs, $cl) = der_at($d, $ctl);
    my (@certs, $signer_infos);
    for my $p (@sd[3 .. $#sd]) {
        my ($tag) = der_at($d, $p);
        @certs = map { der_raw($d, $_) } children($d, $p) if $tag == 0xa0;
        $signer_infos = $p if $tag == 0x31;
    }
    my @si = $signer_infos ? children($d, $signer_infos) : ();
    die "it has " . scalar(@si) . " signers, not one\n" unless @si == 1;
    my @f = children($d, $si[0]);
    my ($issuer_at, $serial_at) = children($d, $f[1]);
    my ($issuer, $serial) = (der_raw($d, $issuer_at), der_raw($d, $serial_at));
    my $digest = $DIGESTS{oid_str(content($d, (children($d, $f[2]))[0]))}
        or die "its digest algorithm is unknown\n";
    die "it has no signed attributes\n" unless (der_at($d, $f[3]))[0] == 0xa0;
    my %attrs;
    for my $a (children($d, $f[3])) {
        my @a = children($d, $a);
        $attrs{oid_str(content($d, $a[0]))} = content($d, (children($d, $a[1]))[0]);
    }
    die "its content type attribute is not a CTL\n"
        unless oid_str($attrs{'1.2.840.113549.1.9.3'} // '') eq '1.3.6.1.4.1.311.10.1';
    die "its message digest does not match the list\n"
        unless ($attrs{'1.2.840.113549.1.9.4'} // '') eq $digest->[1]->(substr $d, $cs, $cl);

    my ($signer, @others);
    for my $c (@certs) {
        my ($tbs) = children($c, 0);
        my @t = children($c, $tbs);
        shift @t if (der_at($c, $t[0]))[0] == 0xa0;
        if (!$signer && der_raw($c, $t[0]) eq $serial && der_raw($c, $t[2]) eq $issuer) {
            $signer = $c;
        } else {
            push @others, $c;
        }
    }
    die "it does not carry its signer's certificate\n" unless $signer;
    die "its signer is not for root list signing\n"
        unless grep { $_ eq $ROOT_LIST_SIGNER } cert_ekus($signer);
    spew("$tmp/signer.pem", pem($signer));
    spew("$tmp/others.pem", join '', map { pem($_) } @others);
    spew("$tmp/attrs", "\x31" . substr der_raw($d, $f[3]), 1);
    spew("$tmp/signature", content($d, $f[5]));
    open my $key, '-|', 'openssl', 'x509', '-in', "$tmp/signer.pem", '-pubkey', '-noout'
        or die "openssl: $!\n";
    my $pub = do { local $/; <$key> };
    close $key;
    die "openssl cannot read its signer's key\n" if $? || !$pub;
    spew("$tmp/pub.pem", $pub);
    die "its signature does not verify with its signer's key\n"
        if run_quiet('openssl', 'dgst', "-$digest->[0]", '-verify', "$tmp/pub.pem",
                     '-signature', "$tmp/signature", "$tmp/attrs");
    my @untrusted = @others ? ('-untrusted', "$tmp/others.pem") : ();
    make_path("$tmp/no-ca-path");
    delete local $ENV{SSL_CERT_FILE};
    delete local $ENV{SSL_CERT_DIR};
    die "its signer does not chain to a Microsoft root: " . log_tail() . "\n"
        if run_quiet('openssl', 'verify', '-attime', $attime, '-CAfile', $anchors,
                     '-CApath', "$tmp/no-ca-path", no_ca_store(), @untrusted,
                     "$tmp/signer.pem");
}

# Checks the signature of the CTL in <stl> against the anchors in <pem> and
# that it has <usage>; returns the error, or '' when it holds.
sub check_ctl {
    my ($stl, $pem, $usage) = @_;
    my $d = slurp($stl);
    my $info = eval {
        my $i = parse_ctl($d);
        verify_signed($d, $pem, epoch($i->{this_update}));
        $i;
    };
    return $@ =~ s/\n\z//r unless $info;
    return "its usage is @{$info->{usages}}, not $usage"
        unless "@{$info->{usages}}" eq $usage;
    return '';
}

# Checks that the hexadecimal sequence number <seq> is not lower than the one
# in the file <path>, when it exists; returns the error, or '' when it is not.
sub check_sequence {
    my ($path, $seq) = @_;
    return '' unless -s $path;
    my $old = slurp($path) =~ s/\s+//gr;
    my ($new_n, $old_n) = map { (uc($_ // '') =~ s/^0+//r) } $seq, $old;
    return '' if length $new_n > length $old_n
        || (length $new_n == length $old_n && $new_n ge $old_n);
    return "its sequence number " . ($seq // 'none') . " is lower than $old, that of the list taken before";
}

# Checks that the certificate in <path> has the SHA-1 <id>; returns the error,
# or '' when it has.
sub check_crt {
    my ($path, $id) = @_;
    my $sha1 = uc sha1_hex(slurp($path));
    return $sha1 eq $id ? '' : "its SHA-1 is $sha1, not $id";
}

# The certificate with SHA-1 <id>, from the cache or downloaded into it.
sub certificate {
    my ($cache, $id) = @_;
    my $path = "$cache/crt/$id.crt";
    download("$BASE/$id.crt", $path) unless -s $path;
    my $error = check_crt($path, $id);
    if ($error) {
        unlink $path;
        die "fetch-trust-lists.pl: $BASE/$id.crt: $error\n";
    }
    return slurp($path);
}

# Downloads the certificates with the SHA-1s <ids> that the cache lacks, four
# at a time, and moves each into the cache once its SHA-1 is checked. The
# server answers more parallel requests with 503; one that fails here, or
# comes with another SHA-1, is left to certificate(), which downloads it
# again on its own and fails the run when that does not get it either.
sub prefetch {
    my ($cache, @ids) = @_;
    my @missing = grep { !-s "$cache/crt/$_.crt" } @ids;
    return unless @missing;
    make_path("$tmp/crt");
    spew("$tmp/curl.cfg", join '', map { "url = \"$BASE/$_.crt\"\noutput = \"$tmp/crt/$_.crt\"\n" } @missing);
    run_quiet('curl', '-sS', '-f', '--retry', '5', '--connect-timeout', '30', '--max-time', '30',
              '--parallel', '--parallel-max', '4', '--config', "$tmp/curl.cfg");
    for my $id (@missing) {
        # A transfer cut short leaves a part of the file.
        next unless -s "$tmp/crt/$id.crt" && !check_crt("$tmp/crt/$id.crt", $id);
        rename "$tmp/crt/$id.crt", "$cache/crt/$id.crt"
            or die "fetch-trust-lists.pl: $cache/crt/$id.crt: $!\n";
        $downloads++;
    }
}

# The PEM of the anchors, each checked against its SHA-256.
sub anchors {
    my ($cache) = @_;
    my $pem = '';
    for my $id (sort keys %ANCHORS) {
        my $der = certificate($cache, $id);
        die "fetch-trust-lists.pl: the anchor $id has SHA-256 " . sha256_hex($der) . "\n"
            unless sha256_hex($der) eq $ANCHORS{$id};
        $pem .= pem($der);
    }
    spew("$tmp/anchors.pem", $pem);
    return "$tmp/anchors.pem";
}

# The list of kind <name>: its cabinet fetched or confirmed current, the CTL
# extracted and checked, its sequence number recorded in the cache. Returns
# the CTL file.
sub list {
    my ($cache, $anchors, $name) = @_;
    my $l = $LISTS{$name};
    my $cab = "$cache/$l->{cab}";
    download("$BASE/$l->{cab}", $cab);
    my $out = "$tmp/$l->{stl}";
    die "fetch-trust-lists.pl: $l->{cab} has no $l->{stl}\n"
        if run_quiet('tar', '-xf', $cab, '-C', $tmp, $l->{stl}) || !-s $out;
    my $error = check_ctl($out, $anchors, $l->{usage});
    my $seq = $error ? undef : parse_ctl(slurp($out))->{sequence};
    $error ||= check_sequence("$cache/$l->{stl}.sequence", $seq);
    if ($error) {
        unlink $cab;
        die "fetch-trust-lists.pl: $BASE/$l->{cab}: $l->{stl}: $error\n";
    }
    spew("$cache/$l->{stl}.sequence", ($seq // '0') . "\n");
    return $out;
}

# The degenerate PKCS #7 SignedData that carries <certs>.
sub p7c {
    my $certs = join '', sort @_;
    my $sd = tlv(0x30, tlv(0x02, "\1") . tlv(0x31, '')
                 . tlv(0x30, tlv(0x06, "\x2a\x86\x48\x86\xf7\x0d\x01\x07\x01"))
                 . tlv(0xa0, $certs) . tlv(0x31, ''));
    return tlv(0x30, tlv(0x06, "\x2a\x86\x48\x86\xf7\x0d\x01\x07\x02") . tlv(0xa0, $sd));
}

# The files fetch writes into <certs-dir>.
sub outputs { return ('authroot.p7c', map { $LISTS{$_}{stl} } sort keys %LISTS); }

# Fetches and checks the lists and roots and writes them, as described at the
# top. Returns the record and the number of roots written.
sub fetch {
    my ($cache_root, $certs_dir, $record) = @_;
    my $cache = "$cache_root/trust-lists";
    make_path("$cache/crt", $certs_dir);
    my $anchors = anchors($cache);
    my $lines = '';
    my %stl;
    for my $name (sort keys %LISTS) {
        my $stl = list($cache, $anchors, $name);
        my $info = parse_ctl(slurp($stl));
        $stl{$name} = { file => $stl, info => $info };
        $lines .= sprintf "%s sequence %s effective %s-%s-%sT%s:%s:%sZ\n", $LISTS{$name}{stl},
            $info->{sequence} // 'none', unpack 'A4 A2 A2 A2 A2 A2', full_time($info->{this_update});
    }
    my @ids = grep { !$WINE_BUILTIN{$_} } @{$stl{authroot}{info}{subjects}};
    prefetch($cache, @ids);
    spew("$certs_dir/authroot.p7c", p7c(map { certificate($cache, $_) } @ids));
    spew("$certs_dir/$LISTS{$_}{stl}", slurp($stl{$_}{file})) for keys %LISTS;
    spew($record, $lines);
    chmod 0644, $record, map { "$certs_dir/$_" } outputs();
    return ($lines, scalar @ids);
}

# A self-signed certificate for the usage <eku> in <dir>/root.pem, with its
# key in <dir>/key.pem; returns its DER.
sub test_root {
    my ($dir, $eku) = @_;
    make_path($dir);
    spew("$dir/req.cnf", "[req]\ndistinguished_name = dn\nprompt = no\nx509_extensions = ext\n"
         . "[dn]\nCN = fetch-trust-lists.pl self-test\n"
         . "[ext]\nbasicConstraints = critical,CA:TRUE\n"
         . "keyUsage = critical,digitalSignature,keyCertSign\nextendedKeyUsage = $eku\n");
    die "fetch-trust-lists.pl: self-test: cannot make a test root: " . log_tail() . "\n"
        if run_quiet('openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-sha256',
                     '-days', '30', '-config', "$dir/req.cnf", '-keyout', "$dir/key.pem",
                     '-out', "$dir/root.pem")
        || run_quiet('openssl', 'x509', '-in', "$dir/root.pem", '-outform', 'DER',
                     '-out', "$dir/root.der");
    return slurp("$dir/root.der");
}

# A root list in <dir>/list.stl that the certificate test_root made in <dir>
# signs, in the form of Microsoft's: a CTL whose message digest attribute is
# the digest of the CTL's contents octets.
sub test_list {
    my ($dir, $cert) = @_;
    my @t = gmtime(time + 120);
    my $now = sprintf '%02d%02d%02d%02d%02d%02dZ', $t[5] % 100, $t[4] + 1, @t[3, 2, 1, 0];
    my $ctl = tlv(0x30, oid_tlv($LISTS{authroot}{usage})) . tlv(0x02, "\1") . tlv(0x17, $now)
        . tlv(0x30, oid_tlv('1.3.14.3.2.26') . tlv(0x05, ''))
        . tlv(0x30, tlv(0x30, tlv(0x04, "\0" x 20) . tlv(0x31, '')));
    my $attrs = tlv(0x30, oid_tlv('1.2.840.113549.1.9.3') . tlv(0x31, oid_tlv('1.3.6.1.4.1.311.10.1')))
        . tlv(0x30, oid_tlv('1.2.840.113549.1.9.4') . tlv(0x31, tlv(0x04, Digest::SHA::sha256($ctl))));
    spew("$dir/attrs", tlv(0x31, $attrs));
    die "fetch-trust-lists.pl: self-test: cannot sign a test list: " . log_tail() . "\n"
        if run_quiet('openssl', 'dgst', '-sha256', '-sign', "$dir/key.pem", '-out', "$dir/sig",
                     "$dir/attrs");
    my ($tbs) = children($cert, 0);
    my @f = children($cert, $tbs);
    shift @f if (der_at($cert, $f[0]))[0] == 0xa0;
    my $sha256 = tlv(0x30, oid_tlv('2.16.840.1.101.3.4.2.1') . tlv(0x05, ''));
    my $si = tlv(0x30, tlv(0x02, "\1") . tlv(0x30, der_raw($cert, $f[2]) . der_raw($cert, $f[0]))
                 . $sha256 . tlv(0xa0, $attrs)
                 . tlv(0x30, oid_tlv('1.2.840.113549.1.1.1') . tlv(0x05, ''))
                 . tlv(0x04, slurp("$dir/sig")));
    my $sd = tlv(0x30, tlv(0x02, "\1") . tlv(0x31, $sha256)
                 . tlv(0x30, oid_tlv('1.3.6.1.4.1.311.10.1') . tlv(0xa0, tlv(0x30, $ctl)))
                 . tlv(0xa0, $cert) . tlv(0x31, $si));
    spew("$dir/list.stl", tlv(0x30, oid_tlv('1.2.840.113549.1.7.2') . tlv(0xa0, $sd)));
    return "$dir/list.stl";
}

# Checks, after a fetch into <certs-dir>, that a second fetch takes
# everything from the cache and writes the same files, and that the checks
# reject a list with one byte changed, a certificate under another SHA-1, a
# list signed under a root that only SSL_CERT_DIR and SSL_CERT_FILE trust, a
# list whose signer is not for root list signing, and an older list.
sub self_test {
    my ($cache_root, $certs_dir) = @_;
    my $cache = "$cache_root/trust-lists";
    $downloads = 0;
    fetch($cache_root, "$tmp/again", "$tmp/again.record");
    die "fetch-trust-lists.pl: self-test: a second fetch downloaded $downloads files\n"
        if $downloads;
    for my $f (outputs()) {
        die "fetch-trust-lists.pl: self-test: a second fetch wrote another $f\n"
            unless slurp("$tmp/again/$f") eq slurp("$certs_dir/$f");
    }

    my $anchors = anchors($cache);
    my $d = slurp("$tmp/again/authroot.stl");
    my $at = int(length($d) / 2);
    substr($d, $at, 1) = chr(ord(substr $d, $at, 1) ^ 1);
    spew("$tmp/flipped.stl", $d);
    die "fetch-trust-lists.pl: self-test: a list with byte $at changed passes\n"
        unless check_ctl("$tmp/flipped.stl", $anchors, $LISTS{authroot}{usage});
    my ($id, $other) = sort keys %ANCHORS;
    die "fetch-trust-lists.pl: self-test: certificate $id passes as $other\n"
        unless check_crt("$cache/crt/$id.crt", $other);

    # A list signed under a root that openssl would take from the environment.
    my $signer = test_root("$tmp/env-root", $ROOT_LIST_SIGNER);
    my $list = test_list("$tmp/env-root", $signer);
    my $error = check_ctl($list, "$tmp/env-root/root.pem", $LISTS{authroot}{usage});
    die "fetch-trust-lists.pl: self-test: a list under its own root fails: $error\n" if $error;
    make_path("$tmp/env-root/dir");
    open my $hash, '-|', 'openssl', 'x509', '-in', "$tmp/env-root/root.pem", '-hash', '-noout'
        or die "openssl: $!\n";
    my $name = <$hash> // '';
    close $hash;
    chomp $name;
    die "fetch-trust-lists.pl: self-test: no subject hash\n" unless $name =~ /^[0-9a-f]{8}$/;
    spew("$tmp/env-root/dir/$name.0", slurp("$tmp/env-root/root.pem"));
    {
        local $ENV{SSL_CERT_DIR} = "$tmp/env-root/dir";
        local $ENV{SSL_CERT_FILE} = "$tmp/env-root/root.pem";
        $error = check_ctl($list, $anchors, $LISTS{authroot}{usage});
    }
    die "fetch-trust-lists.pl: self-test: a list under a root in SSL_CERT_DIR passes\n"
        unless $error =~ /does not chain to a Microsoft root/;

    # A list whose signer is for code signing only.
    $signer = test_root("$tmp/code-root", '1.3.6.1.5.5.7.3.3');
    $list = test_list("$tmp/code-root", $signer);
    $error = check_ctl($list, "$tmp/code-root/root.pem", $LISTS{authroot}{usage});
    die "fetch-trust-lists.pl: self-test: a list signed for code signing passes\n"
        unless $error =~ /not for root list signing/;

    # A list older than the cached one.
    my $seq = parse_ctl(slurp("$tmp/again/authroot.stl"))->{sequence};
    spew("$tmp/newer.sequence", "1$seq\n");
    die "fetch-trust-lists.pl: self-test: an older list passes\n"
        unless check_sequence("$tmp/newer.sequence", $seq);
    die "fetch-trust-lists.pl: self-test: the same list fails\n"
        if check_sequence("$cache/authroot.stl.sequence", $seq);
    print "    self-test: a second fetch downloads nothing; rejected are a changed list, a\n"
        . "    certificate under another SHA-1, a list under a root in SSL_CERT_DIR, a\n"
        . "    signer without root list signing and an older list\n";
}

if (@ARGV == 3 && $ARGV[0] eq '--self-test') {
    self_test(@ARGV[1, 2]);
    exit 0;
}
@ARGV == 3 or die "usage: fetch-trust-lists.pl <cache-dir> <certs-dir> <record>\n"
    . "       fetch-trust-lists.pl --self-test <cache-dir> <certs-dir>\n";
my ($lines, $roots) = fetch(@ARGV);
print map { "    $_\n" } split /\n/, $lines;
print "    $roots roots, $downloads files downloaded\n";
