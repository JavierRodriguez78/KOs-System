#!/usr/bin/env python3
"""Positive and negative fixtures for the migratable cpuload evidence."""
import copy
from pathlib import Path
import sys
import unittest

sys.dont_write_bytecode=True
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from ring3_cpuload_test import check_load_windows

class Windows(unittest.TestCase):
    def setUp(self):
        self.aggregates=[]
        self.cores=[]
        # Each CPU does work, but not all in the same window.
        for seq,background in enumerate(((15,0,20,0),(0,15,0,20)),10):
            self.aggregates.append(dict(seq=str(seq),cpus="4",ticks="400",bg_ticks=str(sum(background)),bg_units="100"))
            for cpu,bg in enumerate(background):
                self.cores.append(dict(seq=str(seq),cpu=str(cpu),state="online",busy="80",idle="20",bg=str(bg)))
    def check(self):
        return check_load_windows(self.aggregates,self.cores,4,2)
    def test_migratable_distribution(self):
        self.assertEqual(self.check(),[15,15,20,20])
    def test_missing_core(self):
        self.cores.pop()
        with self.assertRaises(AssertionError): self.check()
    def test_duplicate_core(self):
        self.cores[1]=copy.copy(self.cores[0])
        with self.assertRaises(AssertionError): self.check()
    def test_duplicate_sequence(self):
        self.aggregates[1]["seq"]="10"
        with self.assertRaises(AssertionError): self.check()
    def test_idle_core_with_coherent_aggregate(self):
        self.cores[0]["bg"]="0"
        self.aggregates[0]["bg_ticks"]="20"
        with self.assertRaises(AssertionError): self.check()
    def test_bad_aggregate(self):
        self.aggregates[1]["bg_ticks"]="999"
        with self.assertRaises(AssertionError): self.check()
    def test_zero_work(self):
        for row in self.aggregates: row["bg_units"]="0"
        with self.assertRaises(AssertionError): self.check()

if __name__=="__main__":
    unittest.main()
