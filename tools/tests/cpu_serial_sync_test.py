import re
import sys
import unittest
from pathlib import Path

sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from cpu_telemetry_test import completed_serial, serial_matches
from cpu_model_file_test import model_result_pattern

class SerialSync(unittest.TestCase):
    def test_partial_status_reproduces_hosted_failure(self):
        partial = "cpumodel: file /crc.mdl status=bad-c"
        self.assertEqual(re.findall(r"cpumodel: file /crc\.mdl .*", partial), [partial])
        self.assertEqual(serial_matches(r"cpumodel: file /crc\.mdl .*", partial), [])
        full = partial + "hecksum bytes=1636\n"
        self.assertEqual(serial_matches(model_result_pattern("crc.mdl"),full), [full.rstrip()])

    def test_record_must_end_and_have_size(self):
        p=model_result_pattern("crc.mdl")
        self.assertEqual(serial_matches(p,"cpumodel: file /crc.mdl status=bad-c\n"),[])
        self.assertEqual(serial_matches(p,"cpumodel: file /crc.mdl status=bad-checksum bytes=1636"),[])
        self.assertEqual(serial_matches(p,"cpumodel: file /crc.mdl status=bad-checksum bytes=1636\n"),
                         ["cpumodel: file /crc.mdl status=bad-checksum bytes=1636"])

    def test_valid_model_requires_all_fields(self):
        p=model_result_pattern("deep.mdl")
        line="cpumodel: file /deep.mdl status=ok shape=6-16-12-5 params=381 bytes=1636 model=0 trained=0 input=sample result=ok change_pp=-10"
        self.assertEqual(serial_matches(p,line+"\n"),[line])
        self.assertEqual(serial_matches(p,line.rsplit(" ",1)[0]+"\n"),[])
        self.assertEqual(serial_matches(p,line.replace("deep.mdl","old.mdl")+"\n"),[])

    def test_historical_and_ongoing_lines(self):
        valid="cpustat: seq=10 complete=1\n"
        self.assertEqual(completed_serial(valid+"cpustat: seq=11"),valid)
        self.assertEqual(serial_matches(r"cpustat: .*",valid+"cpustat: seq=11"),
                         [valid.rstrip()])
        self.assertEqual(completed_serial("no newline"),"")

if __name__=="__main__":
    unittest.main()
