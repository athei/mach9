#!/usr/bin/perl
# sign-pe.pl <cert.cer> <pe>...: give each <pe> an Authenticode signature
# (SHA-256, PKCS #7 SignedData in the file's certificate table) made with a
# key generated for this run, and write that key's self-signed code-signing
# certificate to <cert.cer> (DER). The key lives only in a private temporary
# directory and is deleted before the script exits, so nothing but the
# certificate outlasts the run and the certificate vouches only for the files
# signed here.
#
# The image hash follows the Authenticode specification, which Wine's
# wintrust follows too (SOFTPUB_HashPEFile): the file, padded with zeros to a
# multiple of 8 bytes, without the CheckSum field and the certificate table's
# data directory entry. The signature is appended as the only
# WIN_CERTIFICATE, the data directory entry points at it, and the CheckSum is
# recomputed. Nothing before the old end of the file changes otherwise, so
# headers, sections and the hybrid ARM64X metadata stay as they were. A file
# that already has a certificate table is an error.
#
# openssl from PATH makes the key and certificate and signs; LibreSSL, which
# macOS ships, and OpenSSL 3 both work.
use strict;
use warnings;
use Digest::SHA qw(sha256);
use File::Temp qw(tempdir);

@ARGV >= 2 or die "usage: sign-pe.pl <cert.cer> <pe>...\n";
my ($cert_out, @files) = @ARGV;

my $SHA256 = '2.16.840.1.101.3.4.2.1';
my $SPC_INDIRECT_DATA = '1.3.6.1.4.1.311.2.1.4';

sub der_len {
    my ($n) = @_;
    return chr($n) if $n < 0x80;
    my $b = '';
    while ($n) { $b = chr($n & 0xff) . $b; $n >>= 8; }
    return chr(0x80 | length $b) . $b;
}
sub tlv { my ($tag, $content) = @_; return chr($tag) . der_len(length $content) . $content; }
sub seq { return tlv(0x30, join '', @_); }
sub octets { return tlv(0x04, $_[0]); }
sub int1 { return tlv(0x02, chr($_[0])); }
my $NULL = "\x05\x00";
sub oid {
    my @arc = split /\./, $_[0];
    my $b = chr(40 * $arc[0] + $arc[1]);
    for my $v (@arc[2 .. $#arc]) {
        my $e = chr($v & 0x7f);
        $v >>= 7;
        while ($v) { $e = chr(0x80 | ($v & 0x7f)) . $e; $v >>= 7; }
        $b .= $e;
    }
    return tlv(0x06, $b);
}
# DER orders the members of a SET OF by their encodings.
sub set_of { return tlv(0x31, join '', sort @_); }
sub algid { return seq(oid($_[0]), $NULL); }

# (tag, offset of the contents, length of the contents) of the TLV at $pos.
sub der_at {
    my ($d, $pos) = @_;
    my $tag = ord substr $d, $pos, 1;
    my $len = ord substr $d, $pos + 1, 1;
    my $hdr = 2;
    if ($len & 0x80) {
        my $n = $len & 0x7f;
        $len = 0;
        $len = ($len << 8) | ord substr $d, $pos + 2 + $_, 1 for 0 .. $n - 1;
        $hdr += $n;
    }
    return ($tag, $pos + $hdr, $len);
}
sub der_raw {
    my ($d, $pos) = @_;
    my (undef, $start, $len) = der_at($d, $pos);
    return substr $d, $pos, $start - $pos + $len;
}

sub slurp {
    my ($path) = @_;
    open my $fh, '<:raw', $path or die "sign-pe.pl: $path: $!\n";
    local $/;
    my $d = <$fh>;
    close $fh;
    return $d;
}
sub spew {
    my ($path, $d) = @_;
    open my $fh, '>:raw', $path or die "sign-pe.pl: $path: $!\n";
    print $fh $d or die "sign-pe.pl: $path: $!\n";
    close $fh or die "sign-pe.pl: $path: $!\n";
}

umask 077;
my $tmp = tempdir(CLEANUP => 1);

# Runs openssl with its chatter (genrsa's progress dots) in a log that is
# shown only when it fails.
sub run {
    open my $saved, '>&', \*STDERR or die "sign-pe.pl: stderr: $!\n";
    open STDERR, '>', "$tmp/openssl.log" or die "sign-pe.pl: $tmp/openssl.log: $!\n";
    my $status = system('openssl', @_);
    open STDERR, '>&', $saved or die "sign-pe.pl: stderr: $!\n";
    return if $status == 0;
    print STDERR slurp("$tmp/openssl.log");
    die "sign-pe.pl: openssl $_[0] failed\n";
}
my $key = "$tmp/key.pem";
my $cfg = "$tmp/req.cnf";
spew($cfg, <<'EOF');
[req]
distinguished_name = dn
prompt = no
[dn]
CN = Mach9 build signing
[ext]
basicConstraints = critical,CA:FALSE
keyUsage = critical,digitalSignature
extendedKeyUsage = codeSigning
subjectKeyIdentifier = hash
EOF
run('genrsa', '-out', $key, '2048');
run('req', '-new', '-x509', '-key', $key, '-sha256', '-days', '3650',
    '-config', $cfg, '-extensions', 'ext', '-outform', 'DER', '-out', "$tmp/cert.der");
my $cert = slurp("$tmp/cert.der");

# IssuerAndSerialNumber from the certificate: tbsCertificate is
# [0] version, serialNumber, signature, issuer, ...
my (undef, $tbs_at) = der_at($cert, 0);
my (undef, $p) = der_at($cert, $tbs_at);
my ($tag) = der_at($cert, $p);
$p += length der_raw($cert, $p) if $tag == 0xa0;
my $serial = der_raw($cert, $p);
$p += length $serial;
$p += length der_raw($cert, $p);
my $issuer = der_raw($cert, $p);

for my $file (@files) {
    my $d = slurp($file);
    die "sign-pe.pl: $file: not a PE file\n" unless substr($d, 0, 2) eq 'MZ';
    my $nt = unpack 'V', substr $d, 0x3c, 4;
    die "sign-pe.pl: $file: not a PE file\n" unless substr($d, $nt, 4) eq "PE\0\0";
    my $opt = $nt + 24;
    my $magic = unpack 'v', substr $d, $opt, 2;
    my ($count_at, $dirs_at) =
        $magic == 0x20b ? ($opt + 108, $opt + 112)
      : $magic == 0x10b ? ($opt + 92, $opt + 96)
      : die "sign-pe.pl: $file: unknown optional header magic $magic\n";
    die "sign-pe.pl: $file: no certificate table entry\n"
        if unpack('V', substr $d, $count_at, 4) < 5;
    my $checksum_at = $opt + 64;
    my $secdir_at = $dirs_at + 4 * 8;
    die "sign-pe.pl: $file: already has a certificate table\n"
        if unpack('V', substr $d, $secdir_at, 4) || unpack('V', substr $d, $secdir_at + 4, 4);

    $d .= "\0" x ((8 - length($d) % 8) % 8);
    my $image_hash = sha256(substr($d, 0, $checksum_at)
                          . substr($d, $checksum_at + 4, $secdir_at - $checksum_at - 4)
                          . substr($d, $secdir_at + 8));

    # SpcIndirectDataContent with SpcPeImageData as signtool writes it: no
    # flags set, and the file link "<<<Obsolete>>>" as a BMPString.
    my $obsolete = join '', map { "\0$_" } split //, '<<<Obsolete>>>';
    my $pe_image_data = seq(tlv(0x03, "\0"), tlv(0xa0, tlv(0xa2, tlv(0x80, $obsolete))));
    my $indirect = seq(seq(oid('1.3.6.1.4.1.311.2.1.15'), $pe_image_data),
                       seq(algid($SHA256), octets($image_hash)));
    my (undef, $indirect_at) = der_at($indirect, 0);
    my $message_digest = sha256(substr $indirect, $indirect_at);

    my @attrs = (
        seq(oid('1.2.840.113549.1.9.3'), set_of(oid($SPC_INDIRECT_DATA))),
        seq(oid('1.2.840.113549.1.9.4'), set_of(octets($message_digest))),
        seq(oid('1.3.6.1.4.1.311.2.1.12'), set_of(seq())),
        seq(oid('1.3.6.1.4.1.311.2.1.11'), set_of(seq(oid('1.3.6.1.4.1.311.2.1.21')))),
    );
    my $attrs = set_of(@attrs);
    spew("$tmp/attrs", $attrs);
    run('dgst', '-sha256', '-sign', $key, '-out', "$tmp/sig", "$tmp/attrs");
    my $signature = slurp("$tmp/sig");

    my $signer_info = seq(int1(1), seq($issuer, $serial), algid($SHA256),
                          "\xa0" . substr($attrs, 1),
                          algid('1.2.840.113549.1.1.1'), octets($signature));
    my $signed_data = seq(int1(1), set_of(algid($SHA256)),
                          seq(oid($SPC_INDIRECT_DATA), tlv(0xa0, $indirect)),
                          tlv(0xa0, $cert), set_of($signer_info));
    my $pkcs7 = seq(oid('1.2.840.113549.1.7.2'), tlv(0xa0, $signed_data));

    my $entry = $pkcs7 . "\0" x ((8 - length($pkcs7) % 8) % 8);
    my $win_cert = pack('Vvv', 8 + length $entry, 0x0200, 0x0002) . $entry;
    substr($d, $secdir_at, 8) = pack 'VV', length $d, length $win_cert;
    $d .= $win_cert;

    substr($d, $checksum_at, 4) = "\0\0\0\0";
    my $sum = 0;
    for my $w (unpack 'v*', $d) {
        $sum += $w;
        $sum = ($sum & 0xffff) + ($sum >> 16);
    }
    substr($d, $checksum_at, 4) = pack 'V', ($sum + length $d) & 0xffffffff;

    spew("$file.signed", $d);
    chmod((stat $file)[2] & 07777, "$file.signed") or die "sign-pe.pl: $file: $!\n";
    rename "$file.signed", $file or die "sign-pe.pl: $file: $!\n";
}

unlink $key or die "sign-pe.pl: $key: $!\n";
spew($cert_out, $cert);
chmod 0644, $cert_out or die "sign-pe.pl: $cert_out: $!\n";
