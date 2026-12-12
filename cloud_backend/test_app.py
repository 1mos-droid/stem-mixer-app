import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import numpy as np
from fastapi.testclient import TestClient

import app as service


class UploadTests(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = Path(self.dir.name)
        self.tasks = self.root / "tasks"
        self.tasks.mkdir()
        self.addCleanup(self.dir.cleanup)
        self.addCleanup(patch.stopall)
        patch.object(service, "TASKS_DIR", self.tasks).start()
        patch.object(service.tempfile, "tempdir", str(self.root)).start()
        self.client = TestClient(service.app)
        self.type = {"Content-Type": "application/octet-stream"}

    def test_success_removes_original_then_cleanup_removes_outputs(self):
        seen = []

        def fake_separator(source, task_dir):
            self.assertEqual(source.read_bytes(), b"test track")
            seen.append(source)
            task_dir.mkdir()
            (task_dir / "bass.mp3").write_bytes(b"stem")
            return {"task_id": task_dir.name, "streams": {}}

        with patch.object(service, "_separate_audio", side_effect=fake_separator):
            response = self.client.post("/api/v1/separations", content=b"test track", headers=self.type)
        self.assertEqual(response.status_code, 200)
        self.assertFalse(seen[0].parent.exists())
        task_id = response.json()["task_id"]
        self.assertTrue((self.tasks / task_id / "bass.mp3").exists())
        for _ in range(2):
            self.assertEqual(self.client.delete(f"/cleanup/{task_id}").status_code, 200)
        self.assertFalse((self.tasks / task_id).exists())

    def test_failed_job_removes_original_and_partial_outputs(self):
        def fail(source, task_dir):
            task_dir.mkdir()
            (task_dir / "unfinished").write_bytes(b"partial")
            raise ValueError("bad file")

        with patch.object(service, "_separate_audio", side_effect=fail):
            result = self.client.post("/api/v1/separations", content=b"invalid audio", headers=self.type)
        self.assertEqual(result.status_code, 422)
        self.assertEqual(list(self.root.iterdir()), [self.tasks])
        self.assertEqual(list(self.tasks.iterdir()), [])

    def test_chunks_over_limit_removed_even_without_content_length(self):
        with patch.object(service, "MAX_UPLOAD_BYTES", 4):
            result = self.client.post(
                "/api/v1/separations", content=iter([b"a", b"b", b"cdef"]), headers=self.type
            )
        self.assertEqual(result.status_code, 413)
        self.assertEqual(list(self.root.iterdir()), [self.tasks])

    def test_old_gradio_upload_route_is_not_available(self):
        self.assertEqual(self.client.post("/gradio_api/upload").status_code, 404)


class MusicAnalysisTests(unittest.TestCase):
    def test_unstable_chord_is_not_published(self):
        # A short G-major island between stable C and F major passages.
        c = np.array([int(i in (0, 4, 7)) for i in range(12)])
        g = np.roll(c, 7)
        f = np.roll(c, 5)
        chroma = np.column_stack([c] * 40 + [g] * 11 + [f] * 40)
        labels = [x["chord"] for x in service._extract_chords(chroma, 22050)]
        self.assertEqual(labels, ["C Major", "F Major"])

    def test_silence_has_no_key(self):
        self.assertIsNone(service._detect_key(np.zeros((12, 100))))


if __name__ == "__main__":
    unittest.main()
