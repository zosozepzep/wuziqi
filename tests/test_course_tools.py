import copy
import json
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from arena import command_for, resolve_config, run_game
from course_referee import CourseReferee
from game_record import Position, load_openings, validate_record
from generate_openings import generate


class CourseToolTests(unittest.TestCase):
    def test_adjudication_and_last_move(self):
        position = Position(15, "course2025", {"center_first": False})
        for move in [(7,6),(0,0),(7,8),(0,2),(6,7),(0,4),(8,7),(0,6)]:
            position.play(*move)
        self.assertFalse(position.is_legal(7,7))
        self.assertEqual(position.play(7,7), "white_win")
        self.assertEqual(position.board_reason, "double_three")
        with self.assertRaises(ValueError):
            position.play(1,1)
        position = Position(15, "course2025")
        for move in [(7,7),(0,0),(7,6),(0,2),(7,8),(0,4),(6,7),(0,6),(8,7)]:
            position.play(*move)
        self.assertEqual(position.result, "ongoing")
        self.assertEqual(CourseReferee(position.board).foul((7,7)), "double_three")

    def test_options_validation_digest_and_rollback(self):
        for options in ({"bad": 1}, {"center_first": 1}, {"white_opening":"bad"}, []):
            with self.assertRaises(ValueError):
                Position(15, "course2025", options)
        with self.assertRaises(ValueError):
            Position(9, "course2025")
        position = Position(15, "course2025", {"white_opening":"upper"})
        before = copy.deepcopy(position.__dict__)
        with self.assertRaises(ValueError):
            position.play(0,0)
        self.assertEqual(position.__dict__, before)
        position.play(7,7)
        before = copy.deepcopy(position.__dict__)
        with self.assertRaises(ValueError):
            position.play(6,7)
        self.assertEqual(position.__dict__, before)
        position.play(8,7)
        self.assertNotEqual(Position(15,"course2025").digest(), Position(15,"course2025", {"white_opening":"upper"}).digest())

    def test_openings_reproducibility_and_matching(self):
        options = {"center_first": True, "white_opening":"upper"}
        openings = generate(8, 451, rules="course2025", rules_options=options)
        self.assertEqual(openings, generate(8,451,rules="course2025",rules_options=options))
        for opening in openings:
            self.assertGreater(opening["moves"][1][0], 7)
            position = Position(15,"course2025",options)
            for move in opening["moves"]:
                self.assertTrue(position.is_legal(*move))
                position.play(*move)
            self.assertEqual(position.result,"ongoing")
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)/"openings.json"
            path.write_text(json.dumps({"schema_version":1,"rules_version":1,"rules":"course2025","size":15,
                                        "rules_options":options,"openings":openings}))
            self.assertEqual(load_openings(path,15,"course2025",options),openings)
            with self.assertRaises(ValueError):
                load_openings(path,15,"course2025")

    def match(self, fault, moves=(), center_first=False, limit=10):
        with tempfile.TemporaryDirectory() as directory:
            folder = Path(directory)
            data = {"root":str(ROOT),"size":15,"rules":"course2025","rules_options":{"center_first":center_first,"white_opening":"upper"},
                    "time_ms":0,"nodes":1,"max_moves":limit,"hard_timeout_ms":1000,"openings":"unused",
                    "engines":{k:{"name":k,"command":[sys.executable,str(ROOT/"tests/fake_engine.py"),"--fault",fault if k=="a" else "none"]} for k in ("a","b")}}
            path=folder/"config.json"
            path.write_text(json.dumps(data))
            config=resolve_config(path)
            self.assertEqual(command_for(config,"a")[-4:],["--center-first",str(int(center_first)),"--white-opening","upper"])
            record=run_game(config,{"id":"test","family":"test","moves":list(moves)},"a","test",folder)
            validate_record(record)
            return record

    def test_foul_record_and_metadata_tampering(self):
        opening=[(7,6),(14,0),(7,8),(14,2),(6,7),(14,4),(8,7),(14,6)]
        record=self.match("foul",opening)
        self.assertEqual(record["termination"],"forbidden_move")
        self.assertEqual(record["result"],"b_win")
        self.assertEqual(record["board_reason"],"double_three")
        self.assertFalse(record["trainable"])
        for field,value in (("board_reason","none"),("rules_version",2),("rules_options",{"center_first":False,"white_opening":"any"}),
                            ("failed_engine","b"),("result","a_win")):
            changed=copy.deepcopy(record)
            changed[field]=value
            with self.assertRaises(ValueError,msg=field):
                validate_record(changed)
        changed=copy.deepcopy(record)
        changed.update(termination="normal",trainable=True)
        with self.assertRaises(ValueError):
            validate_record(changed)

    def test_false_no_move_and_truncation(self):
        self.assertEqual(self.match("false_no_move")["termination"],"protocol_error")
        record=self.match("none",center_first=True,limit=4)
        self.assertEqual(record["result"],"incomplete")
        self.assertFalse(record["trainable"])
        self.assertEqual(record["moves"][0]["row"],7)
        self.assertGreater(record["moves"][1]["row"],7)
        record.update(termination="no_legal_move",result="b_win")
        with self.assertRaises(ValueError):
            validate_record(record)


if __name__ == "__main__":
    unittest.main()
