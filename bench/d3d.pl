#!/usr/bin/perl
# d3d.pl, the numbers of d3d.sh:
#
# d3d.pl load <file> <prefix>: until it is killed, write every 5 s how many
#   cores the whole machine used, and how many of them the prefix's Wine
#   processes and Metal's compiler.
# d3d.pl frames <trace directory> <seconds> <run>.json [<skip>]: take the last
#   <seconds> of the Metal layer with the most frames in the trace, or with
#   <skip> the <seconds> that begin <skip> seconds after its first frame, and
#   write what the other two commands read. <run>.load is the run's file from
#   load, if there is one.
# d3d.pl run <name> <file.json>: print one run.
# d3d.pl table <a> <b> <rounds> <out>: print, for the runs a1 to a<rounds> on
#   the tree <a> and b1 to b<rounds> on <b>, the median and the range per
#   tree, and the median and the range of the rounds' ratios b/a. Runs of
#   different sizes are an error.
#
# macOS records two things per layer, and neither is enough alone:
#
# - Counters per second, of all frames, the skipped ones included. A skipped
#   frame is one a later frame replaced before the display showed it. The
#   average comes from these counters. macOS writes none during a pause, so
#   their frames are divided by the time from the first counter to the last
#   one, pauses included, and not by the time they cover.
# - The time of the present of each shown frame. The slowest 1 % is the frame
#   rate of the mean of the longest hundredth of the times between them. A
#   skipped frame is missing here, and its time counts for the frame after
#   it, so this number is too low once a program runs faster than the display
#   refreshes. It is printed as "invalid" when more than 5 % of the frames
#   were not shown.
#
# A pause that reaches over an end of the measured time counts with its part
# inside, for both numbers.
#
# The counters also have the time each frame spent on the GPU. "GPU" in a run's
# line is its mean per frame, and the share of the run the GPU was busy with
# such frames: near 100 % the GPU limits the frame rate, well below it the
# processor or a wait does. The table repeats the time per frame.
#
# "others" in a run's line is how many cores everything but the run's Wine
# session used during the measured time. Metal's compiler is in it and shown
# apart, because nothing says which program one of its processes works for.
# The WindowServer is in it, and so are processes that live shorter than 5 s,
# the run's own included.
use strict;
use warnings;
use JSON::PP;
use List::Util qw(max min sum0);
use Time::HiRes;
use Time::Local qw(timegm);

use constant MAX_HIDDEN => 0.05;

$SIG{__DIE__} = sub { print STDERR @_; exit 1 };

# The median, the lowest and the highest of the values.
sub spread {
    my @v = sort { $a <=> $b } @_;
    my $median = @v % 2 ? $v[$#v / 2] : ($v[@v / 2 - 1] + $v[@v / 2]) / 2;
    return ($median, $v[0], $v[-1]);
}

# The wineserver of the prefix. It runs in a directory named after the
# prefix's device and inode, see init_server_dir() in Wine's ntdll.
sub server {
    my ($prefix) = @_;
    my @stat = stat $prefix or return undef;
    my $dir = sprintf '/server-%x-%x', @stat[0, 1];
    my $pid;
    for (`lsof -nP -a -u $< -c wineserver -d cwd -F pn 2>/dev/null`) {
        $pid = $1 if /^p(\d+)/;
        return $pid if /^n.*\Q$dir\E$/;
    }
    return undef;
}

# The processes that are connected to the wineserver, and itself. The sockets
# of the processes name their other end; those of the server do not always.
sub session {
    my ($server) = @_;
    my (%served, %clients, $pid);
    for (`lsof -nP -a -U -u $< -F pdn 2>/dev/null`) {
        if (/^p(\d+)/) { $pid = $1 }
        elsif (/^d(\S+)/) { $served{$1} = 1 if $pid == $server }
        elsif (/^n->(\S+)/) { push @{ $clients{$1} }, $pid }
    }
    return ($server, map { @{ $clients{$_} // [] } } keys %served);
}

# The processor time in seconds of all processes, of the session's and of
# Metal's compilers, by their ids.
sub processor_times {
    my ($prefix) = @_;
    my (%all, %compiler);
    for (`ps -Ao pid=,time=,comm=`) {
        my ($pid, $time, $name) = /^\s*(\d+)\s+(\S+)\s+(.*)$/ or next;
        my $seconds = 0;
        $seconds = $seconds * 60 + $_ for split /:/, $time;
        $all{$pid} = $seconds;
        $compiler{$pid} = $seconds if $name =~ /\/MTLCompilerService$/;
    }
    my $server = server($prefix);
    my %own = $server ? map { $_ => $all{$_} // 0 } session($server) : ();
    return (\%all, \%own, \%compiler);
}

# The cores a group of processes used since the times in <old>. Those are the
# times of all processes, as a process can be missing from its group once.
sub cores {
    my ($old, $new, $seconds) = @_;
    return sum0(map { max(0, $new->{$_} - ($old->{$_} // 0)) } keys %$new) / $seconds;
}

sub load {
    my ($out, $prefix) = @_;
    my $cores = `sysctl -n hw.ncpu`;
    open(my $file, '>', $out) or die "d3d.pl: $out: $!\n";
    $file->autoflush(1);
    my $pid = open(my $in, '-|', 'iostat', '-n', '0', '-w', '5') or die "d3d.pl: iostat: $!\n";
    $SIG{TERM} = sub { kill 'TERM', $pid; exit 0 };
    my ($then, $old);
    while (<$in>) {
        my ($idle) = /^\s*\d+\s+\d+\s+(\d+)\s/ or next;
        my ($now, $new, @groups) = (Time::HiRes::time(), processor_times($prefix));
        # iostat's first line is the mean since the machine started.
        if (defined $then) {
            printf $file "%.3f %.3f %.2f %.2f %.2f\n", $then, $now, $cores * (100 - $idle) / 100,
                map { cores($old, $_, $now - $then) } @groups;
        }
        ($then, $old) = ($now, $new);
    }
}

# The cores other processes used between two times, and Metal's compiler alone,
# or nothing without samples.
sub others {
    my ($file, $from, $to) = @_;
    open(my $in, '<', $file) or return;
    my ($time, $used, $compiled) = (0, 0, 0);
    while (<$in>) {
        my ($start, $end, $all, $own, $compiler) = split;
        my $inside = min($end, $to) - max($start, $from);
        next if $inside <= 0;
        $time += $inside;
        $used += $inside * max(0, $all - $own);
        $compiled += $inside * $compiler;
    }
    return $time > 0 ? ($used / $time, $compiled / $time) : ();
}

# The seconds since 1970 of a date such as 2026-01-31T10:20:30.123Z.
sub epoch {
    my ($y, $mon, $d, $h, $min, $s, $fraction) = $_[0] =~ /^(\d+)-(\d+)-(\d+)T(\d+):(\d+):(\d+)(\.\d+)?Z$/ or return undef;
    return timegm($s, $min, $h, $d, $mon - 1, $y) + ($fraction // 0);
}

# The layer with the most frames of the one trace in the directory. A layer
# that never showed a frame has no list of them.
sub busiest_layer {
    my ($dir) = @_;
    my @traces = glob "\Q$dir\E/*.atrc";
    die "d3d.pl: $dir does not hold one trace\n" if @traces != 1;
    open(my $in, '-|', 'metalperftrace', 'overview', '--json-include-timeline', $traces[0])
        or die "d3d.pl: metalperftrace: $!\n";
    my $trace = eval { local $SIG{__DIE__}; decode_json(do { local $/; <$in> }) };
    my ($layer) = sort { @{ $b->{'On-Glass Drawable Timeline'} } <=> @{ $a->{'On-Glass Drawable Timeline'} } }
        grep { $_->{'On-Glass Drawable Timeline'} } map { @{ $_->{Layers} // [] } } ref $trace eq 'ARRAY' ? @$trace : ();
    die "d3d.pl: $traces[0] has no frames\n" if !$layer;
    return $layer;
}

sub frames {
    my ($dir, $seconds, $out, $skip) = @_;
    my $layer = busiest_layer($dir);
    my @presents = map { $_->{'In-Flight Drawable Info'}{'CPU End-to-End Walltime Interval'}{'End MCT Seconds'} }
        @{ $layer->{'On-Glass Drawable Timeline'} };
    die "d3d.pl: $dir covers less than " . ($seconds + ($skip // 0)) . " s\n"
        if @presents < 2 || $presents[-1] - $presents[0] < $seconds + ($skip // 0);
    my $start = defined $skip ? $presents[0] + $skip : $presents[-1] - $seconds;
    my $end = $start + $seconds;

    my @all = @{ $layer->{'Stats Timeline'} };
    my @counters = grep { $_->{'Start MCT Seconds'} >= $start && $_->{'End MCT Seconds'} <= $end } @all;
    die "d3d.pl: $dir has no counters in the measured time\n" if !@counters;
    # A counter that reaches over an end is left out with its time, but not the
    # pause that can follow or precede it.
    my $over = sub { my ($t) = @_; (grep { $_->{'Start MCT Seconds'} < $t && $_->{'End MCT Seconds'} > $t } @all)[0] };
    my ($first, $last) = ($over->($start), $over->($end));
    my $from = $first ? $first->{'End MCT Seconds'} : $start;
    my $to = $last ? $last->{'Start MCT Seconds'} : $end;
    my @stats = map { ($_->{'Presented Frame Stats'}, $_->{'Skipped Frame Stats'}) } @counters;
    my $counted = sum0(map { $_->{'Frame Count'} } @stats);
    my $gpu_ms = sum0(map { $_->{'On-GPU Walltime Stats'}{'Total (ms)'} } @stats);
    my $fps = $counted / ($to - $from);

    my @shown = grep { $_ > $start && $_ < $end } @presents;
    my @ends = ($start, @shown, $end);
    my @times = sort { $b <=> $a } map { $ends[$_] - $ends[$_ - 1] } 1 .. $#ends;
    my $slowest = int(@times / 100) || 1;
    my $hidden = 1 - @shown / ($fps * $seconds);
    my $size = $layer->{'Configuration Timeline'}[-1];
    # Both clocks run at the same rate, so one counter's date gives every date.
    my $date = epoch($counters[-1]{'End Date'} // '');
    my $shift = defined $date ? $date - $counters[-1]{'End MCT Seconds'} : undef;
    my $load = $out =~ s/\.json$/.load/r;
    my ($others, $compiler) = defined $shift ? others($load, $start + $shift, $end + $shift) : ();
    open(my $file, '>', $out) or die "d3d.pl: $out: $!\n";
    print $file encode_json({
        size => "$size->{'Width (pixels)'}x$size->{'Height (pixels)'}",
        average => $fps,
        slowest => $slowest / sum0(@times[0 .. $slowest - 1]),
        hidden => $hidden > 0 ? $hidden : 0,
        longest_ms => 1000 * $times[0],
        gpu_ms => $gpu_ms / $counted,
        gpu_busy => $gpu_ms / 1000 / ($to - $from),
        others => $others,
        compiler => $compiler,
    });
    close($file) or die "d3d.pl: $out: $!\n";
}

sub read_run {
    my ($file) = @_;
    open(my $in, '<', $file) or die "d3d.pl: $file: $!\n";
    return decode_json(do { local $/; <$in> });
}

sub print_run {
    my ($name, $file) = @_;
    my $run = read_run($file);
    printf "d3d: %-14s %9s  average %6.1f fps  slowest 1 %% %7s fps  longest %6.1f ms  not shown %4.1f %%  GPU %5.2f ms, %3.0f %%  others %s\n",
        $name, $run->{size}, $run->{average},
        $run->{hidden} > MAX_HIDDEN ? 'invalid' : sprintf('%.1f', $run->{slowest}),
        $run->{longest_ms}, 100 * $run->{hidden}, $run->{gpu_ms}, 100 * $run->{gpu_busy},
        defined $run->{others} ? sprintf('%.1f cores, %.1f of them Metal\'s compiler', @$run{qw(others compiler)}) : 'unknown';
}

sub table {
    my ($name_a, $name_b, $rounds, $out) = @_;
    my @a = map { read_run("$out/a$_.json") } 1 .. $rounds;
    my @b = map { read_run("$out/b$_.json") } 1 .. $rounds;
    my %sizes = map { $_->{size} => 1 } @a, @b;
    die "d3d.pl: the runs have different sizes: @{[sort keys %sizes]}\n" if keys %sizes > 1;
    printf "\n%-12s | %-24s | %-24s | %s\n", 'median', "a: $name_a", "b: $name_b", "b/a, rounds: $rounds";
    for my $row (['average fps', 'average'], ['slowest 1 %', 'slowest'], ['GPU ms/frame', 'gpu_ms']) {
        my ($title, $key) = @$row;
        if ($key eq 'slowest' && grep { $_->{hidden} > MAX_HIDDEN } @a, @b) {
            printf "%-12s | invalid: more than 5 %% of a run's frames were not shown\n", $title;
            next;
        }
        my @cells = map { sprintf '%.1f (%.1f to %.1f)', spread(map { $_->{$key} } @$_) } \@a, \@b;
        my $ratio = sprintf '%.3f (%.3f to %.3f)',
            spread(map { $b[$_]{$key} / $a[$_]{$key} } 0 .. $rounds - 1);
        printf "%-12s | %-24s | %-24s | %s\n", $title, @cells, $ratio;
    }
}

my $mode = shift // '';
if ($mode eq 'load' && @ARGV == 2) {
    load(@ARGV);
} elsif ($mode eq 'frames' && (@ARGV == 3 || @ARGV == 4)) {
    frames(@ARGV);
} elsif ($mode eq 'run' && @ARGV == 2) {
    print_run(@ARGV);
} elsif ($mode eq 'table' && @ARGV == 4) {
    table(@ARGV);
} else {
    die "Usage: d3d.pl load <file> <prefix> | frames <trace directory> <seconds> <run>.json [<skip>] | run <name> <file.json> | table <a> <b> <rounds> <out>\n";
}
