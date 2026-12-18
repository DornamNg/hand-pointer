package org.hvrg.handpointer;

import java.util.Arrays;
import java.util.Locale;

/** Tiny reservoir for latency samples; summary() logs p50/p95/max/mean and resets. */
final class TimingStats {
    private final double[] samples = new double[2048];
    private int count;

    synchronized void add(double ms) {
        if (ms >= 0.0 && count < samples.length) samples[count++] = ms;
    }

    synchronized String summaryAndReset(String name) {
        if (count == 0) return null;
        final int n = count;
        count = 0;
        final double[] a = Arrays.copyOf(samples, n);
        Arrays.sort(a);
        double sum = 0.0;
        for (double v : a) sum += v;
        return String.format(Locale.ROOT, "%s[n=%d p50=%.1f p95=%.1f max=%.1f]",
                name, n, percentile(a, 0.50), percentile(a, 0.95), a[n - 1]);
    }

    private static double percentile(double[] sorted, double p) {
        final int idx = (int) Math.round(p * (sorted.length - 1));
        return sorted[Math.max(0, Math.min(sorted.length - 1, idx))];
    }
}
