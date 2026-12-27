#!/usr/bin/perl
# d3d.pl, the numbers of d3d.sh:
#
# d3d.pl load <file> <prefix>: until it is killed, write every 5 s how many
#   cores the whole machine used, and how many of them the prefix's Wine
#   processes and Metal's compiler.
# d3d.pl frames <trace directory> <seconds> <run>.json [<skip> [<part>]]: take
#   the last <seconds> of the Metal layer with the most frames in the trace, or
#   with <skip> the <seconds> that begin <skip> seconds after its first frame,
#   and write what the other two commands read. With <part>, <skip> counts from
#   the start of the benchmark that <run>.log names, and which has to last
#   <part> seconds. <run>.load is the run's file from load, and <run>.gpu the one
#   from gpu-state, if there are any.
# d3d.pl run <name> <file.json>: print one run.
# d3d.pl table <a> <b> <rounds> <out>: print, for the runs a1 to a<rounds> of
#   the side <a> and b1 to b<rounds> of <b>, the median and the range per side,
#   and the median and the range of the rounds' ratios b/a. Runs of different
#   sizes are an error.
# d3d.pl about <VERSION>: print the Mac, its macOS and the Wine of the bundle
#   whose lib/wine/tests/VERSION it is.
# d3d.pl record <table> <program> <api> <rounds> <out> <noise>...: add the
#   comparison in <out> to a table of results. <out> and the comparisons of the
#   default tree with itself are directories of d3d.sh with <rounds> rounds each.
#   The default tree is dxmt-vkd3d, which older bundles call dxmt. For D3D12 the
#   table has the names of OLD_NAMES, so that the lines of all bundles connect.
# d3d.pl record-alone <table> <program> <api> <rounds> <out> <result>: add the
#   other tree of the comparison in <out> alone, for a program that does not get
#   through on the default tree. Only the runs b1 to b<rounds> have to be there.
#   The default tree's line gets 0 rounds and <result>, such as "no result, GPU
#   hang", in place of its average. Neither line has a ratio or a noise.
# d3d.pl history <table> <program>: print the lines of the programs whose name
#   begins with <program>, each with its change against the line before it on
#   the same Mac, and the components whose commits changed. Lines of two Macs
#   do not compare, because the trees can have different limits. After another
#   macOS the ratios compare, while the default tree has the same commits.
#
# macOS records two things per layer, and neither is enough alone:
#
# - Counters per second, of all frames, the skipped ones included. A skipped
#   frame is one a later frame replaced before the display showed it. The
#   average comes from these counters. macOS writes none during a pause, so
#   their frames are divided by the time from the first counter to the last
#   one, pauses included, and not by the time they cover. The last counter of
#   a program can be missing, although it presented frames in that time: then
#   the time of the average ends with the first of these frames. More than
#   MAX_UNCOUNTED seconds of them are an error. So are frames without a
#   counter before that, when they are more than MAX_BETWEEN of the counted
#   ones: the average would be too low by about as much. The list can lack the
#   frames of such a time too. So a time that has neither a counter nor a listed
#   frame on the display is an error when it is more than MAX_BETWEEN of the
#   average's time.
# - A list of the shown frames, with the time of the present of each. The
#   slowest 1 % is the frame rate of the mean of the longest hundredth of the
#   times between them. A skipped frame is missing here, and its time counts
#   for the frame after it, so this number is too low once a program runs
#   faster than the display refreshes. The times between the presents do not
#   show a frame that stays on the display too long. The list has how long each
#   one was there, so the slowest 1 % is printed from these times too.
#
# The number from the times on the display is up to half lower than the one from
# the presents, and in some runs several percent higher. The cause of the
# difference is not known. The one from the presents is the main number. A
# comparison of two sides counts only when the rule of docs/maintenance.md gives
# the same result for both: otherwise record writes "bases disagree" with both
# ratios in place of the ratio.
#
# The list can lack frames that the display showed. The counters then have no
# skipped frames, and the frame before the gap in the list was on the display
# for a part of the time to the next one only. The rest of that time belongs to
# the frames that the list lacks. The slowest 1 % of the run takes a guess for it:
# frames as long as the longest one that the counters have at that time, or a
# single frame when a part of it has no counter. The run's line then says how many
# frames the list lacks at least.
#
# This guess can be wrong by more than the 5 % from which a difference between two
# sides counts. So a comparison has no slowest 1 % when the list lacks more than
# MAX_LACKING frames of any run. A single one is as long as its gap, and nothing
# is guessed. Two can share a gap, and nothing says how long each was. Nothing
# says how many frames a gap had that no counter covers, so it counts as more than
# MAX_LACKING.
#
# The slowest 1 % is printed as "invalid" when more than MAX_HIDDEN of the frames
# were not shown. Those are the skipped ones, and the listed frames of a time
# without a counter, because nothing says how many were skipped there.
#
# A pause that reaches over an end of the measured time counts with its part
# inside, for both numbers.
#
# A program with menus and a loading screen before its benchmark has no fixed
# time from its first frame to it, and a pause in the frames is no mark either: a
# stutter looks the same. With <part> the run's log has to have one line
# "d3d: benchmark <process> <start> <end>", with the id of the process that draws
# and both times in seconds since 1970, from the program's own record of its
# benchmark. The benchmark may be PART_TOLERANCE seconds longer or shorter than
# <part>, so both trees measure the same scenes of a benchmark whose camera
# follows the time. Anything else is an error, and so is a benchmark that the
# frames of that process do not cover.
#
# The counters also have the time each frame spent on the GPU. "GPU" in a run's
# line is its mean per frame, and the share of the run the GPU was busy with
# such frames: near 100 % the GPU limits the frame rate, well below it the
# processor or a wait does. The table repeats the time per frame.
#
# "state" is the GPU's mean performance state while it was on. macOS lowers it
# when the machine gets hot, and the same frame then takes the GPU longer.
#
# "others" in a run's line is how many cores everything but the run's Wine
# session used during the measured time. Metal's compiler is in it and shown
# apart, because nothing says which program one of its processes works for.
# The WindowServer is in it, and so are processes that live shorter than 5 s,
# the run's own included.
#
# A table of results has one line per tree and comparison, with the medians of
# the rounds. "ratio" is the tree's median ratio to the default tree, and "noise"
# how far the median ratio of the default tree to itself was from 1, in the
# comparison where it was farthest.
# record refuses a comparison
#
# - of fewer than MIN_ROUNDS rounds,
# - with a round in which other processes used more than MAX_OTHERS cores, or
#   with runs of different sizes,
# - of a bundle that does not name the commit of every component, or
# - whose noise was measured with other settings, another bundle, Mac or macOS,
#   or in more or fewer rounds, or
# - that the table has, from the same Mac, macOS and commits.
use strict;
use warnings;
use JSON::PP;
use List::Util qw(max min sum0);
use Time::HiRes;
use Time::Local qw(timegm);

use constant MAX_HIDDEN => 0.05;
use constant MAX_LACKING => 1;
# A shorter time between two listed frames is no gap in the list.
use constant LEAST_GAP => 0.001;
use constant MAX_OTHERS => 2;
use constant MIN_ROUNDS => 5;
use constant PART_TOLERANCE => 1;
use constant MAX_UNCOUNTED => 2;
use constant MAX_BETWEEN => 0.005;
# How far a median ratio is from 1 when it counts as a difference.
use constant DIFFERENCE => 0.05;
# The names of older bundles for the trees with the same D3D12.
use constant OLD_NAMES => { dxmt => 'dxmt-vkd3d', mullion => 'dxmt-mullion' };
use constant PINS => qw(mesa dxmt vkd3d-proton mullion fex);
use constant COLUMNS => qw(day machine macos program api size tree wine), PINS,
    qw(rounds average slowest gpu_ms gpu_busy ratio_average ratio_slowest noise_average noise_slowest);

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

# The GPU's mean performance state between two times, weighted by the time it was
# on, or nothing without samples.
sub gpu_state {
    my ($file, $from, $to) = @_;
    open(my $in, '<', $file) or return;
    my ($time, $sum) = (0, 0);
    while (<$in>) {
        my ($start, $end, $idle, $state) = split;
        next if !defined $state;
        my $on = (min($end, $to) - max($start, $from)) * (1 - $idle);
        next if $on <= 0;
        $time += $on;
        $sum += $on * $state;
    }
    return $time > 0 ? $sum / $time : undef;
}

# The seconds since 1970 of a date such as 2026-01-31T10:20:30.123Z.
sub epoch {
    my ($y, $mon, $d, $h, $min, $s, $fraction) = $_[0] =~ /^(\d+)-(\d+)-(\d+)T(\d+):(\d+):(\d+)(\.\d+)?Z$/ or return undef;
    return timegm($s, $min, $h, $d, $mon - 1, $y) + ($fraction // 0);
}

# The layer with the most frames of the one trace in the directory, or of one
# process in it. A layer that never showed a frame has no list of them.
sub busiest_layer {
    my ($dir, $process) = @_;
    my @traces = glob "\Q$dir\E/*.atrc";
    die "d3d.pl: $dir does not hold one trace\n" if @traces != 1;
    open(my $in, '-|', 'metalperftrace', 'overview', '--json-include-timeline', $traces[0])
        or die "d3d.pl: metalperftrace: $!\n";
    my $trace = eval { local $SIG{__DIE__}; decode_json(do { local $/; <$in> }) };
    my ($layer) = sort { @{ $b->{'On-Glass Drawable Timeline'} } <=> @{ $a->{'On-Glass Drawable Timeline'} } }
        grep { $_->{'On-Glass Drawable Timeline'} } map { @{ $_->{Layers} // [] } }
        grep { !defined $process || $_->{PID} == $process } ref $trace eq 'ARRAY' ? @$trace : ();
    die "d3d.pl: $traces[0] has no frames" . (defined $process ? " of process $process" : '') . "\n" if !$layer;
    return $layer;
}

# The process, the start and the end of the benchmark that a run's log names.
sub benchmark {
    my ($log, $part) = @_;
    my @lines = slurp($log) =~ /^d3d: benchmark (\d+) (\d+(?:\.\d+)?) (\d+(?:\.\d+)?)$/mg;
    die "d3d.pl: $log does not name one benchmark\n" if @lines != 3;
    my ($process, $start, $end) = @lines;
    die sprintf("d3d.pl: the benchmark in %s lasted %.1f s, not %d s\n", $log, $end - $start, $part)
        if abs($end - $start - $part) > PART_TOLERANCE;
    return ($process, $start, $end);
}

# The difference between the date and the clock of a layer's times. Both run at
# the same rate, so one counter's date gives every date.
sub clock_shift {
    my ($counter) = @_;
    my $date = epoch($counter->{'End Date'} // '');
    return defined $date ? $date - $counter->{'End MCT Seconds'} : undef;
}

# The share of the frames between two times that were skipped or may have been:
# of the listed frames without a counter nothing says it.
sub hidden {
    my ($all, $counters, $presents) = @_;
    my $counts = sub { my ($counter) = @_; return defined $counter->{'Skipped Frame Stats'}{'Frame Count'} };
    my ($shown, $skipped) = map { my $kind = $_; sum0(map { $_->{$kind}{'Frame Count'} } grep { $counts->($_) } @$counters) }
        'Presented Frame Stats', 'Skipped Frame Stats';
    my $unknown = grep { my $t = $_; !grep { $counts->($_) && $_->{'Start MCT Seconds'} <= $t && $_->{'End MCT Seconds'} >= $t } @$all } @$presents;
    return ($skipped + $unknown) / ($shown + $skipped + $unknown);
}

# When the program presented a frame of the list.
sub present {
    return $_[0]{'In-Flight Drawable Info'}{'CPU End-to-End Walltime Interval'}{'End MCT Seconds'};
}

# The counters that cover a part of the time between two times.
sub counters_in {
    my ($all, $from, $to) = @_;
    return grep { $_->{'Start MCT Seconds'} < $to && $_->{'End MCT Seconds'} > $from } @$all;
}

# How much of the time between two times no counter covers.
sub uncounted {
    my ($all, $from, $to) = @_;
    return $to - $from - sum0(map { min($_->{'End MCT Seconds'}, $to) - max($_->{'Start MCT Seconds'}, $from) } counters_in($all, $from, $to));
}

# The gaps in the list from <start> to <end>, each with its own start and end.
sub gaps {
    my ($drawables, $start, $end) = @_;
    my ($shown_until, @gaps);
    for my $frame (@$drawables) {
        my $shown = $frame->{'Start MCT Seconds'};
        push @gaps, [max($shown_until, $start), min($shown, $end)]
            if defined $shown_until && $shown - $shown_until > LEAST_GAP && $shown > $start && $shown_until < $end;
        $shown_until = $shown + $frame->{'Duration MCT Seconds'};
    }
    return @gaps;
}

# The times of the frames in a gap of the list, in the worst case.
sub unlisted {
    my ($all, $from, $to) = @_;
    my $longest = max(map { ($_->{'Frame-On-Glass Interval Stats'}{'Max (ms)'} // 0) / 1000 } counters_in($all, $from, $to));
    return $to - $from if !$longest || uncounted($all, $from, $to) > LEAST_GAP;
    my $whole = int(($to - $from) / $longest);
    my $rest = $to - $from - $whole * $longest;
    return (($longest) x $whole, $rest > LEAST_GAP ? $rest : ());
}

# The times between the presents of the listed frames from <start> to <end>, their
# times on the display, and the times of the frames that the list lacks. A frame
# before a gap in the list is given its time without the gap.
sub frame_times {
    my ($all, $drawables, $start, $end) = @_;
    my (@listed, @on_display, @lacking, $shown_until);
    my $since = $start;
    for my $frame (@$drawables) {
        my $shown = $frame->{'Start MCT Seconds'};
        my $gap = defined $shown_until ? $shown - $shown_until : 0;
        $shown_until = $shown + $frame->{'Duration MCT Seconds'};
        my $inside = min($shown_until, $end) - max($shown, $start);
        push @on_display, $inside if $inside > 0;
        my $present = min(present($frame), $end);
        next if $present <= $start;
        my $time = $present - $since;
        if ($gap > LEAST_GAP) {
            $gap = min($gap, $time);
            push @lacking, unlisted($all, $shown - $gap, $shown);
            $time -= $gap;
        }
        push @listed, $time;
        $since = $present;
        last if $present == $end;
    }
    push @listed, $end - $since if $since < $end;
    return (\@listed, \@on_display, \@lacking);
}

# The frame rate of the longest hundredth of the times.
sub slowest {
    my @times = sort { $b <=> $a } @_;
    my $count = int(@times / 100) || 1;
    return $count / sum0(@times[0 .. $count - 1]);
}

# How many frames the list lacks from <start> to <end>: as many as the counters have
# more than the list, and at least one per gap, or MAX_LACKING + 1 when no counter
# covers a part of the gap. The counters that reach over an end count as a whole.
# Without a gap it lacks none: a frame at an edge can be in the counters or the list
# only.
sub lacking {
    my ($all, $drawables, $start, $end) = @_;
    my @gaps = gaps($drawables, $start, $end) or return 0;
    my @counters = counters_in($all, $start, $end);
    my $listed = 0;
    for my $frame (@$drawables) {
        my $shown_until = $frame->{'Start MCT Seconds'} + $frame->{'Duration MCT Seconds'};
        $listed++ if grep { $_->{'Start MCT Seconds'} < $shown_until && $_->{'End MCT Seconds'} >= $shown_until } @counters;
    }
    my $least = sum0(map { uncounted($all, @$_) > LEAST_GAP ? MAX_LACKING + 1 : 1 } @gaps);
    return max($least, sum0(map { $_->{'Frame-On-Glass Interval Stats'}{Count} // 0 } @counters) - $listed);
}

sub frames {
    my ($dir, $seconds, $out, $skip, $part) = @_;
    my ($process, @marks) = defined $part ? benchmark($out =~ s/\.json$/.log/r, $part) : ();
    my $layer = busiest_layer($dir, $process);
    my @presents = map { present($_) } @{ $layer->{'On-Glass Drawable Timeline'} };
    my @all = @{ $layer->{'Stats Timeline'} };
    my ($begin, $finish) = @presents[0, -1];
    if (defined $part) {
        my $shift = clock_shift($all[-1]) // die "d3d.pl: $dir has no dates\n";
        ($begin, $finish) = map { $_ - $shift } @marks;
        die "d3d.pl: the frames in $dir do not cover the benchmark\n" if $presents[0] > $begin || $presents[-1] < $finish - PART_TOLERANCE;
    }
    die "d3d.pl: $dir covers less than " . ($seconds + ($skip // 0)) . " s\n"
        if @presents < 2 || $finish - $begin < $seconds + ($skip // 0);
    my $start = defined $skip ? $begin + $skip : $finish - $seconds;
    my $end = $start + $seconds;

    my @counters = grep { $_->{'Start MCT Seconds'} >= $start && $_->{'End MCT Seconds'} <= $end } @all;
    die "d3d.pl: $dir has no counters in the measured time\n" if !@counters;
    # A counter that reaches over an end is left out with its time, but not the
    # pause that can follow or precede it.
    my $over = sub { my ($t) = @_; (grep { $_->{'Start MCT Seconds'} < $t && $_->{'End MCT Seconds'} > $t } @all)[0] };
    my ($first, $last) = ($over->($start), $over->($end));
    my $from = $first ? $first->{'End MCT Seconds'} : $start;
    my $to = $last ? $last->{'Start MCT Seconds'} : $end;
    # Frames after the last counter: the next one is missing. A pause before
    # the first of them still counts.
    my $covered = $counters[-1]{'End MCT Seconds'};
    my ($next) = grep { $_ > $covered && $_ < $end } @presents;
    if (!$last && defined $next) {
        die sprintf("d3d.pl: %s has no counters for the last %.1f s with frames\n", $dir, $end - $next) if $end - $next > MAX_UNCOUNTED;
        $to = $next;
    }
    my $between = grep { my $t = $_; $t > $from && $t < $to && !grep { $_->{'Start MCT Seconds'} <= $t && $_->{'End MCT Seconds'} >= $t } @all } @presents;
    my @stats = grep { defined $_->{'Frame Count'} } map { ($_->{'Presented Frame Stats'}, $_->{'Skipped Frame Stats'} // {}) } @counters;
    my $counted = sum0(map { $_->{'Frame Count'} } @stats);
    my $gpu_ms = sum0(map { $_->{'On-GPU Walltime Stats'}{'Total (ms)'} } @stats);
    die sprintf("d3d.pl: %s has no counters for %d frames before its last counter, and %d counted ones\n", $dir, $between, $counted) if $between > MAX_BETWEEN * $counted;
    my $unknown = sum0(map { uncounted(\@all, @$_) } gaps($layer->{'On-Glass Drawable Timeline'}, $from, $to));
    die sprintf("d3d.pl: %s has no counters for %.2f s in which macOS's list lacks frames too\n", $dir, $unknown) if $unknown > MAX_BETWEEN * ($to - $from);
    my $fps = $counted / ($to - $from);

    my ($listed, $on_display, $lacking) = frame_times(\@all, $layer->{'On-Glass Drawable Timeline'}, $start, $end);
    my $size = $layer->{'Configuration Timeline'}[-1];
    my $shift = clock_shift($counters[-1]);
    my $load = $out =~ s/\.json$/.load/r;
    my ($others, $compiler) = defined $shift ? others($load, $start + $shift, $end + $shift) : ();
    my $state = defined $shift ? gpu_state($out =~ s/\.json$/.gpu/r, $start + $shift, $end + $shift) : undef;
    open(my $file, '>', $out) or die "d3d.pl: $out: $!\n";
    print $file encode_json({
        size => "$size->{'Width (pixels)'}x$size->{'Height (pixels)'}",
        average => $fps,
        slowest => slowest(@$listed, @$lacking),
        slowest_display => slowest(@$on_display, @$lacking),
        lacking => lacking(\@all, $layer->{'On-Glass Drawable Timeline'}, $start, $end),
        hidden => hidden(\@all, \@counters, [grep { $_ > $start && $_ < $end } @presents]),
        longest_ms => 1000 * max(@$listed, @$lacking),
        gpu_ms => $gpu_ms / $counted,
        gpu_busy => $gpu_ms / 1000 / ($to - $from),
        gpu_state => $state,
        others => $others,
        compiler => $compiler,
        part => defined $part ? $finish - $begin : undef,
    });
    close($file) or die "d3d.pl: $out: $!\n";
}

sub read_run {
    my ($file) = @_;
    open(my $in, '<', $file) or die "d3d.pl: $file: $!\n";
    my $run = decode_json(do { local $/; <$in> });
    die "d3d.pl: $file is from an older d3d.pl: read its trace again\n" if !defined $run->{lacking};
    return $run;
}

# Why the slowest 1 % of the compared runs does not count, or nothing.
sub invalid {
    my (@runs) = @_;
    return sprintf('more than %g %% of a run\'s frames were not shown', 100 * MAX_HIDDEN) if grep { $_->{hidden} > MAX_HIDDEN } @runs;
    return 'no verdict, macOS\'s list lacks at least ' . max(map { $_->{lacking} } @runs) . ' frames of a run' if grep { $_->{lacking} > MAX_LACKING } @runs;
    return;
}

sub print_run {
    my ($name, $file) = @_;
    my $run = read_run($file);
    printf "d3d: %-14s %9s  average %6.1f fps  slowest 1 %% %7s fps, on the display %7s  longest %6.1f ms  not shown %4.1f %%  GPU %5.2f ms, %3.0f %%, state %s  others %s%s%s\n",
        $name, $run->{size}, $run->{average},
        (map { $run->{hidden} > MAX_HIDDEN ? 'invalid' : sprintf('%.1f', $_) } @$run{qw(slowest slowest_display)}),
        $run->{longest_ms}, 100 * $run->{hidden}, $run->{gpu_ms}, 100 * $run->{gpu_busy},
        defined $run->{gpu_state} ? sprintf('P%.1f', $run->{gpu_state}) : 'unknown',
        defined $run->{others} ? sprintf('%.1f cores, %.1f of them Metal\'s compiler', @$run{qw(others compiler)}) : 'unknown',
        defined $run->{part} ? sprintf('  benchmark of %.1f s', $run->{part}) : '',
        $run->{lacking} ? "  frames that macOS's list lacks: at least $run->{lacking}" : '';
}

sub table {
    my ($name_a, $name_b, $rounds, $out) = @_;
    my @a = map { read_run("$out/a$_.json") } 1 .. $rounds;
    my @b = map { read_run("$out/b$_.json") } 1 .. $rounds;
    my %sizes = map { $_->{size} => 1 } @a, @b;
    die "d3d.pl: the runs have different sizes: @{[sort keys %sizes]}\n" if keys %sizes > 1;
    printf "\n%-12s | %-24s | %-24s | %s\n", 'median', "a: $name_a", "b: $name_b", "b/a, rounds: $rounds";
    for my $row (['average fps', 'average'], ['slowest 1 %', 'slowest'], ['  on display', 'slowest_display'], ['GPU ms/frame', 'gpu_ms']) {
        my ($title, $key) = @$row;
        if ($key =~ /^slowest/ && (my $why = invalid(@a, @b))) {
            printf "%-12s | invalid: %s\n", $title, $why;
            next;
        }
        my @cells = map { sprintf '%.1f (%.1f to %.1f)', spread(map { $_->{$key} } @$_) } \@a, \@b;
        my $ratio = sprintf '%.3f (%.3f to %.3f)',
            spread(map { $b[$_]{$key} / $a[$_]{$key} } 0 .. $rounds - 1);
        printf "%-12s | %-24s | %-24s | %s\n", $title, @cells, $ratio;
    }
    return if grep { !defined $_->{gpu_state} } @a, @b;
    printf "%-12s | %-24s | %-24s |\n", 'GPU state',
        map { sprintf 'P%.1f (%.1f to %.1f)', spread(map { $_->{gpu_state} } @$_) } \@a, \@b;
}

sub slurp {
    my ($file) = @_;
    open(my $in, '<', $file) or die "d3d.pl: $file: $!\n";
    return do { local $/; <$in> };
}

sub about {
    my ($version) = @_;
    my ($wine) = split /\n/, slurp($version);
    my ($gpu) = `ioreg -rd1 -c IOAccelerator -k gpu-core-count` =~ /"gpu-core-count" = (\d+)/
        or die "d3d.pl: ioreg names no GPU cores\n";
    chomp(my ($chip, $memory, $macos, $build) =
        (`sysctl -n machdep.cpu.brand_string`, `sysctl -n hw.memsize`, `sw_vers -productVersion`, `sw_vers -buildVersion`));
    printf "machine=%s, %d GPU cores, %d GB\nmacos=%s %s\nwine=%s\n", $chip, $gpu, $memory / 2**30, $macos, $build, $wine;
}

# A comparison of d3d.sh for record: its trees, what was compared, and the rounds
# of each of the sides, which have to be all they have.
sub comparison {
    my ($dir, $rounds, @sides) = @_;
    my $side = join '', @sides;
    my $most = max(0, map { m{/[$side](\d+)\.json$} ? $1 : () } glob "\Q$dir\E/*.json");
    die "d3d.pl: $dir has $most rounds, not $rounds\n" if $most > $rounds;
    my ($trees, $setup) = split /\n/, slurp("$dir/setup"), 2;
    my %runs;
    for my $side (@sides) {
        for my $round (1 .. $rounds) {
            my $run = "$dir/$side$round";
            die "d3d.pl: $dir has fewer than $rounds rounds\n" if !-e "$run.json";
            push @{ $runs{$side} }, my $numbers = read_run("$run.json");
            die "d3d.pl: other processes used " . ($numbers->{others} // 'an unknown number of') . " cores in $run\n"
                if ($numbers->{others} // MAX_OTHERS + 1) > MAX_OTHERS;
        }
    }
    return { trees => $trees, setup => $setup . slurp("$dir/about"), %runs };
}

# The median ratio b/a of the rounds, or undef where the number is invalid.
sub ratio {
    my ($comparison, $key) = @_;
    my ($a_runs, $b_runs) = @$comparison{qw(a b)};
    return undef if $key =~ /^slowest/ && invalid(@$a_runs, @$b_runs);
    return (spread(map { $b_runs->[$_]{$key} / $a_runs->[$_]{$key} } 0 .. $#$a_runs))[0];
}

sub noise {
    my ($key, @selves) = @_;
    my @ratios = map { ratio($_, $key) } @selves;
    return undef if grep { !defined } @ratios;
    return max(map { abs($_ - 1) } @ratios);
}

# What a median ratio says about the compared tree, by the rule of
# docs/maintenance.md.
sub verdict {
    my ($ratio, $noise) = @_;
    my $difference = abs($ratio - 1);
    return $difference <= DIFFERENCE ? 'no difference' : $difference <= $noise ? 'within the noise' : $ratio < 1 ? 'slower' : 'faster';
}

# The ratio of the slowest 1 % for a table of results: that of the presents, or both
# when the times on the display say something else.
sub slowest_ratio {
    my ($compared, @selves) = @_;
    my @ratios = map { ratio($compared, $_) } qw(slowest slowest_display);
    my @noises = map { noise($_, @selves) } qw(slowest slowest_display);
    return number('%.3f', $ratios[0]) if grep { !defined } @ratios, @noises;
    my @verdicts = map { verdict($ratios[$_], $noises[$_]) } 0, 1;
    return sprintf('%.3f', $ratios[0]) if $verdicts[0] eq $verdicts[1];
    return sprintf('bases disagree: %.3f (%s), on the display %.3f (%s)', map { ($ratios[$_], $verdicts[$_]) } 0, 1);
}

sub number {
    my ($format, $value) = @_;
    return defined $value ? sprintf($format, $value) : 'invalid';
}

# The lines of a table of results.
sub rows {
    my ($table) = @_;
    my ($head, @rows) = split /\n/, slurp($table);
    die "d3d.pl: $table has other columns\n" if ($head // '') ne join("\t", COLUMNS);
    return map { my %row; @row{ (COLUMNS) } = split /\t/; \%row } @rows;
}

# What both lines of a comparison have: the program, the bundle, the Mac, and the
# day and the size of the runs of the side b.
sub conditions {
    my ($program, $api, $rounds, $out, $compared) = @_;
    my %line = $compared->{setup} =~ /^(machine|macos|wine|@{[join '|', PINS]})=(.+)$/mg;
    for (PINS) {
        die "d3d.pl: the bundle does not name the full commit of $_\n" if ($line{$_} // '') !~ /^[0-9a-f]{40}$/;
    }
    die "d3d.pl: the bundle's Wine, $line{wine}, names no commit\n" if $line{wine} !~ /-g[0-9a-f]{7,40}$/;
    my @day = localtime((stat "$out/b$rounds.json")[9]);
    @line{qw(day program api size rounds)} =
        (sprintf('%04d-%02d-%02d', $day[5] + 1900, $day[4] + 1, $day[3]), $program, $api, $compared->{b}[0]{size}, $rounds);
    return %line;
}

# The columns with the medians of a side's own runs, and the tree's name.
sub medians {
    my ($api, $tree, @runs) = @_;
    my $median = sub { my ($key) = @_; (spread(map { $_->{$key} } @runs))[0] };
    return (
        tree => table_name($api, $tree),
        average => sprintf('%.1f', $median->('average')),
        slowest => number('%.1f', invalid(@runs) ? undef : $median->('slowest')),
        gpu_ms => sprintf('%.2f', $median->('gpu_ms')),
        gpu_busy => sprintf('%.2f', $median->('gpu_busy')),
    );
}

# The name a tree has in the table.
sub table_name {
    my ($api, $tree) = @_;
    return $api eq 'D3D12' ? OLD_NAMES->{$tree} // $tree : $tree;
}

# Add the lines of the default tree and of the compared one to a table.
sub add {
    my ($table, $default, $line) = @_;
    my @old = -s $table ? rows($table) : ();
    my @key = (qw(program api size tree machine macos wine), PINS);
    my ($same) = grep { my $row = $_; !grep { $row->{$_} ne $line->{$_} } @key } @old;
    die "d3d.pl: $table has $line->{program} on $line->{tree} from the same Mac, macOS and commits, of $same->{day} with $same->{rounds} rounds;"
        . " remove both lines of that comparison by hand first\n" if $same;
    open(my $file, '>>', $table) or die "d3d.pl: $table: $!\n";
    print $file join("\t", COLUMNS) . "\n" if !-s $table;
    print $file join("\t", @$_{ (COLUMNS) }) . "\n" for $default, $line;
    close($file) or die "d3d.pl: $table: $!\n";
    print "d3d: 2 lines added to $table\n";
}

sub check_record {
    my ($program, $api, $rounds) = @_;
    die "d3d.pl: a program's name and API have no tab, slash or line break\n" if grep { m{[\t\n/\\]} } $program, $api;
    die "d3d.pl: $rounds rounds are too few to record, it takes @{[MIN_ROUNDS]}\n" if $rounds < MIN_ROUNDS;
}

sub record {
    my ($table, $program, $api, $rounds, $out, @noise) = @_;
    check_record($program, $api, $rounds);
    my ($compared, @selves) = map { comparison($_, $rounds, 'a', 'b') } $out, @noise;
    my ($default, $tree) = $compared->{trees} =~ /^(dxmt|dxmt-vkd3d),(.+)$/ or die "d3d.pl: $out does not compare a tree to the default one\n";
    for (0 .. $#noise) {
        die "d3d.pl: $noise[$_] does not compare $default to itself\n" if $selves[$_]{trees} ne "$default,$default";
        die "d3d.pl: $noise[$_] has other settings, or another bundle, Mac or macOS\n" if $selves[$_]{setup} ne $compared->{setup};
    }
    my %dirs = map { join(':', (stat $_)[0, 1]) => 1 } @noise;
    die "d3d.pl: two comparisons of $default with itself are the same one\n" if keys %dirs < @noise;
    my %sizes = map { $_->{size} => 1 } map { @{ $_->{a} }, @{ $_->{b} } } $compared, @selves;
    die "d3d.pl: the runs have different sizes: @{[sort keys %sizes]}\n" if keys %sizes > 1;

    my %line = conditions($program, $api, $rounds, $out, $compared);
    @line{qw(noise_average noise_slowest)} = map { number('%.3f', noise($_, @selves)) } qw(average slowest);
    my @ratios = (number('%.3f', ratio($compared, 'average')), slowest_ratio($compared, @selves));
    print "d3d: slowest 1 %: $ratios[1], no verdict\n" if $ratios[1] =~ /disagree/;
    add($table,
        { %line, medians($api, $default, @{ $compared->{a} }), ratio_average => '1.000', ratio_slowest => '1.000' },
        { %line, medians($api, $tree, @{ $compared->{b} }), ratio_average => $ratios[0], ratio_slowest => $ratios[1] });
}

sub record_alone {
    my ($table, $program, $api, $rounds, $out, $result) = @_;
    check_record($program, $api, $rounds);
    die "d3d.pl: the default tree's result has letters, and no tab or line break\n" if $result !~ /[a-z]/i || $result =~ /[\t\n]/;
    my $compared = comparison($out, $rounds, 'b');
    my ($default, $tree) = $compared->{trees} =~ /^(dxmt|dxmt-vkd3d),(?!\1$)(.+)$/ or die "d3d.pl: $out does not compare a tree to the default one\n";
    my %sizes = map { $_->{size} => 1 } @{ $compared->{b} };
    die "d3d.pl: the runs have different sizes: @{[sort keys %sizes]}\n" if keys %sizes > 1;
    my %line = conditions($program, $api, $rounds, $out, $compared);
    my @invalid = map { $_ => 'invalid' } qw(slowest gpu_ms gpu_busy ratio_average ratio_slowest noise_average noise_slowest);
    add($table,
        { %line, @invalid, tree => table_name($api, $default), rounds => 0, average => $result },
        { %line, @invalid, medians($api, $tree, @{ $compared->{b} }) });
}

# The number of a line, with its change in percent against the line before it.
sub change {
    my ($line, $before, $key) = @_;
    return $line->{$key} if !$before || grep { !/^[\d.]+$/ } $line->{$key}, $before->{$key};
    return sprintf '%s (%+.1f %%)', $line->{$key}, 100 * ($line->{$key} / $before->{$key} - 1);
}

# A commit in short. Wine's version string stays as it is.
sub short {
    return $_[0] =~ s/^([0-9a-f]{12})[0-9a-f]{28}$/$1/r;
}

sub history {
    my ($table, $program) = @_;
    my (%groups, @order);
    for my $line (rows($table)) {
        next if index(lc $line->{program}, lc $program) != 0;
        my $group = join ', ', @$line{qw(program api size tree)};
        push @order, $group if !$groups{$group};
        push @{ $groups{$group} }, $line;
    }
    die "d3d.pl: $table has no program that begins with $program\n" if !@order;
    for my $group (@order) {
        print "\n$group\n";
        printf "%-10s | %-6s | %-17s | %-17s | %-16s | %-17s | %-17s | %s\n",
            'day', 'rounds', 'average fps', 'slowest 1 %', 'GPU ms/frame', 'ratio average', 'ratio slowest 1 %', 'noise';
        my (%last, $previous);
        for my $line (@{ $groups{$group} }) {
            my $before = $last{ $line->{machine} };
            my $same = $before && $before->{macos} eq $line->{macos};
            my @changed = $before ? grep { $before->{$_} ne $line->{$_} } 'wine', PINS : ();
            # DXMT's dxgi.dll presents vkd3d-proton's swapchains.
            my %default = map { $_ => 1 } 'dxmt', $line->{api} eq 'D3D12' ? qw(mesa vkd3d-proton) : ();
            my $ratios = $same || $before && !grep { $default{$_} } @changed;
            printf "%-10s | %-6s | %-17s | %-17s | %-16s | %-17s | %-17s | %s, %s\n",
                @$line{qw(day rounds)}, (map { change($line, $same ? $before : undef, $_) } qw(average slowest gpu_ms)),
                (map { change($line, $ratios ? $before : undef, $_) } qw(ratio_average ratio_slowest)), @$line{qw(noise_average noise_slowest)};
            if (!$previous || $previous->{machine} ne $line->{machine}) {
                print "  on $line->{machine}, macOS $line->{macos}\n";
            }
            print "  changed: ", join(', ', map { "$_ " . short($before->{$_}) . ' to ' . short($line->{$_}) } @changed), "\n" if @changed;
            if ($before && !$same) {
                print "  warning: macOS was $before->{macos} in this Mac's line before: ",
                    $ratios ? "only the ratios compare\n" : "nothing compares, because the default tree changed too\n";
            }
            if ($previous && $previous->{machine} ne $line->{machine}) {
                print "  warning: another Mac than in the line above: the two do not compare\n";
            }
            $last{ $line->{machine} } = $previous = $line;
        }
    }
}

my $mode = shift // '';
if ($mode eq 'load' && @ARGV == 2) {
    load(@ARGV);
} elsif ($mode eq 'frames' && @ARGV >= 3 && @ARGV <= 5) {
    frames(@ARGV);
} elsif ($mode eq 'run' && @ARGV == 2) {
    print_run(@ARGV);
} elsif ($mode eq 'table' && @ARGV == 4) {
    table(@ARGV);
} elsif ($mode eq 'about' && @ARGV == 1) {
    about(@ARGV);
} elsif ($mode eq 'record' && @ARGV >= 6) {
    record(@ARGV);
} elsif ($mode eq 'record-alone' && @ARGV == 6) {
    record_alone(@ARGV);
} elsif ($mode eq 'history' && @ARGV == 2) {
    history(@ARGV);
} else {
    die "Usage: d3d.pl load <file> <prefix> | frames <trace directory> <seconds> <run>.json [<skip> [<part>]] | run <name> <file.json> | table <a> <b> <rounds> <out>"
        . " | about <VERSION> | record <table> <program> <api> <rounds> <out> <noise>..."
        . " | record-alone <table> <program> <api> <rounds> <out> <result> | history <table> <program>\n";
}
