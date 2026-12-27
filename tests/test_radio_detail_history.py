# SPDX-License-Identifier: GPL-3.0-only
"""Synthetic, already-decoded USB snapshots. No device or capture files."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
try:
    from analyze_radio_timing import analyze, MASK
finally:
    sys.path.pop(0)


def histogram(null=0, poll=0, tx=None, staged=0):
    bins = [0]*32
    bins[0:2] = null, poll
    bins[10:20] = tx or [0]*10
    bins[22:24] = staged & 65535, staged >> 16
    return bins


def probe(t, seq, total, bins, serial=0, score=0):
    row = dict(epoch=4, eligible=1, priority=0, priority_build=0, serial=serial, state=0,
               snapshot_us=t & MASK, gaps=[], retry_requested=True)
    retry = dict(state=1, sequence=seq, accepted=1, error=0, total=0, sent_us=0,
                 reply_us=0, start_serial=0, end_serial=0)
    detail = dict(version=1, paired=1, requested_us=t & MASK, state=0, error=0,
                  sent_us=0, reply_us=0, start_serial=0, end_serial=0, histogram=None,
                  rx_score_raw=None, ratio=None, map_valid=0, afh_map=None,
                  map_age_ms=None, afh_mode=None, wait_serial=7)
    request = dict(row, retry=retry, detail=detail)
    retry = dict(retry, state=3, accepted=0, total=total, sent_us=(t+1000) & MASK,
                 reply_us=(t+2000) & MASK, start_serial=serial, end_serial=serial)
    detail = dict(detail, state=1, rx_score_raw=score, ratio=40)
    queued = dict(row, snapshot_us=(t+3000) & MASK, retry_requested=False,
                  retry=retry, detail=detail)
    detail = dict(detail, state=3, histogram=bins, sent_us=(t+55000) & MASK,
                  reply_us=(t+60000) & MASK, start_serial=serial, end_serial=serial)
    return [request, queued, dict(queued, snapshot_us=(t+62000) & MASK, detail=detail)]


class DetailHistoryTest(unittest.TestCase):
    def test_shared_coverage_and_unsigned_wrap(self):
        first = probe(-100000, MASK, 120, histogram(65530, 4, [65535]*10, 0xffffff00),
                      serial=MASK, score=22156)
        second = probe(2000000, 0, 220, histogram(7, 11, list(range(10)), 4096), serial=2, score=31)
        # Gap 0 falls after FCED but before the first FDCE command.
        early = dict(end_us=(-51000) & MASK, duration_us=40000, flags=0, errors=0,
                     tx=4, scan=0, rx=0, flushes=0, max_poll_us=1000)
        first[-1].update(serial=0, gaps=[early])
        first[-1]['detail'].update(start_serial=0, end_serial=0)
        middle = dict(first[-1], snapshot_us=155000, serial=2,
                      gaps=[early, dict(early, end_us=49000), dict(early, end_us=149000, flags=1)])
        rows = [*first, middle, *second, dict(second[-1], snapshot_us=2090000)]
        report = analyze(rows)
        self.assertEqual(report['retry_history']['intervals'][0]['covered_gaps'], [0, 1])
        detail = report.pop('detail_history')
        self.assertEqual(report, analyze([{k:v for k,v in row.items() if k != 'detail'} for row in rows]))
        self.assertEqual(detail['histogram_scope'], 'global')
        self.assertEqual(detail['counts'], dict(samples=2, accepted=2))
        self.assertEqual([x['rx_score_raw'] for x in detail['samples']], [22156, 31])
        span, = detail['intervals']
        self.assertEqual(span['covered_gaps'], [1])
        self.assertEqual((span['elapsed_min_us'], span['elapsed_max_us']), (2095000, 2105000))
        self.assertEqual((span['retry_delta'], span['null_delta'], span['poll_delta']), (100, 13, 7))
        self.assertEqual(span['tx_bin_deltas'], list(range(1,11)))
        self.assertEqual((span['tx_delta'], span['staged_bytes_delta']), (55, 4352))
        self.assertEqual(span['per_second_bounds']['null'], [13e6/2105000, 13e6/2095000])
        self.assertEqual(span['per_second_bounds']['retry'], [100e6/2101000, 100e6/2099000])
        self.assertEqual(span['shared_end_us'], second[1]['retry']['sent_us'])
        self.assertEqual(span['per_second_bounds']['tx_bins'][9], [10e6/2105000, 10e6/2095000])
        self.assertNotIn('rx_score_raw', span)

    def test_fced_arrives_first_and_survives_detail_failure(self):
        a = probe(0, 1, 200, histogram())
        b = probe(2100000, 2, 205, histogram(30))
        self.assertNotIn('detail_history', analyze([a[-1]]))
        self.assertEqual(analyze(a+b[:2])['retry_history']['intervals'][0]['retry_delta'], 5)
        self.assertFalse(analyze(a+b[:2])['detail_history']['intervals'])
        for change in (dict(state=4, error=253, histogram=None), dict(requested_us=0),
                       dict(paired=0), dict(sent_us=2101000), dict(start_serial=8),
                       dict(histogram=None), dict(histogram=[0]*31), dict(histogram=[-1]*32)):
            failed = dict(b[-1], detail=dict(b[-1]['detail'], **change))
            report = analyze(a+b[:2]+[failed,b[-1]])
            self.assertEqual(len(report['retry_history']['intervals']), 1)
            self.assertFalse(report['detail_history']['intervals'])
        # A complete request and reply need no intermediate queued snapshot.
        self.assertEqual(len(analyze([a[0], a[2], b[0], b[2]])['detail_history']['intervals']), 1)

    def test_reject_reset_or_impossible_counts(self):
        a = probe(0, 1, 200, histogram(500, 300, [10]*10, 4096))
        for bins in (histogram(), histogram(501, 300, [10]*10, 0),
                     histogram(500, 300, [9]*10, 4096), histogram(6000, 300, [10]*10, 4096),
                     histogram(510, 305, [510]*10, 4096), histogram(500, 300, [10]*10, 0x7fffffff)):
            b = probe(2100000, 2, 205, bins)
            detail = analyze(a+b)['detail_history']
            self.assertEqual(detail['counts']['counter_discontinuities'], 1)
            self.assertFalse(detail['intervals'])
        b = probe(2100000, 2, 205, a[-1]['detail']['histogram'])
        self.assertEqual(analyze(a+b)['detail_history']['intervals'][0]['tx_delta'], 0)
        b = probe(2100000, 2, 60000, a[-1]['detail']['histogram'])
        self.assertFalse(analyze(a+b)['detail_history']['intervals'])

    def test_reset_both_histories_on_discontinuity(self):
        a = probe(0, 1, 200, histogram())
        b = probe(2100000, 2, 205, histogram(30))
        for rows in (a+[dict(busy=True)]+b, a+[dict(a[-1], eligible=0)]+b,
                     a+[dict(x, epoch=5) for x in b], a+probe(2100000, 3, 205, histogram()),
                     a+probe(2100000, 2, 0, histogram()), a+probe(4500000, 2, 205, histogram()),
                     a+[b[0], b[1], dict(busy=True), b[2]]):
            self.assertFalse(analyze(rows)['detail_history']['intervals'])

    def test_repeated_timestamps_cannot_reuse_an_old_fced_interval(self):
        a = probe(0, 1, 200, histogram())
        b = probe(2100000, 2, 205, histogram(30))
        # Another run with the same timestamps but a counter reset.
        rows = a+b+[dict(busy=True)]+a+probe(2100000, 2, 3, histogram(4))
        report = analyze(rows)
        self.assertEqual(len(report['retry_history']['intervals']), 1)
        self.assertEqual(len(report['detail_history']['intervals']), 1)


if __name__ == '__main__':
    unittest.main()
