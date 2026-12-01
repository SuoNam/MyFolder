"""Regression cases from the full Windows device run, using offline evidence."""

import json
import unittest

from myfolder_worker.research_report import build_report, entry_point_check, partial_report


def proof(ident, tool, data, ok=True):
    return {"id": ident, "tool": tool, "result": json.dumps(data), "ok": ok, "outputShared": True}


class ResearchReportTest(unittest.TestCase):
    def test_archive_tool_report_leads_with_usage_not_runtime_files(self):
        observations = [
            proof("e1", "list_files", {"entries": [{"name": name, "type": "FILE"} for name in
                  ("7z.exe", "7zFM.exe", "7z.dll", "7zG.exe", "msvcp140.dll", "7z.sfx", "uninstall.exe")]}),
            proof("e2", "list_files", {"entries": [{"name": name, "type": "DIRECTORY"} for name in
                  ("Lang", "Resources", "18", "jidecimafobogahglicpmeajcaaaibib")]}),
            proof("e3", "check_files", {"files": [{"state": "PRESENT", "relativePath": "7z.exe"}]}),
        ]
        description, components = build_report(
            "本机发现：7z.dll [e1]\n"
            "本机发现：msvcp140.dll [e1]\n"
            "本机发现：7zG.exe [e1]\n"
            "本机发现：7zFM.exe [e1]\n"
            "本机发现：7z.sfx [e1]\n"
            "本机发现：jidecimafobogahglicpmeajcaaaibib [e2]\n"
            "本机发现：18 [e2]\n"
            "发现项：COMPONENT | Lang | 目录 [e2]\n"
            "发现项：ENTRY_POINT | 7z.exe | 支持命令行归档 [e1][e3]\n"
            "- **使用方法：** 选中归档后点解压；在命令行可使用 x 子命令 [w1]、[w2]\n"
            "**软件用途**：创建和解压压缩归档 [w1]",
            [{"id": "w1"}, {"id": "w2"}], observations)
        self.assertEqual(description.splitlines()[:2], [
            "软件用途：创建和解压压缩归档 [w1]",
            "使用方法：选中归档后点解压；在命令行可使用 x 子命令 [w1][w2]",
        ])
        self.assertIn("7z.exe（文件已核对）", description)
        self.assertEqual(description.count("本机发现："), 3)
        self.assertNotIn(".dll", description)
        self.assertNotIn("Lang", description)
        self.assertNotIn("jidecim", description)
        self.assertEqual([item["name"] for item in components], ["7z.exe"])

    def test_partial_report_preserves_safe_facts_without_guessing(self):
        observations = [proof("e1", "find_files", {"matches": [
            {"type": "FILE", "relativePath": "bin/7z.exe"},
            {"type": "FILE", "relativePath": "bin/msvcp140.dll"}]})]
        output = partial_report([{"id": "w1", "summary": "Unparsed public contents"}], observations)
        self.assertIn("7z.exe（找到文件） [e1]", output)
        self.assertNotIn("msvcp140.dll", output)
        self.assertNotIn("Unparsed public", output)
        self.assertEqual(partial_report([], [proof("e1", "list_files", {}, False)]), "软件清单中存在该软件记录。")

    def test_selected_key_file_requires_exact_positive_observation_and_scope(self):
        components = [{"name": "7z.exe", "kind": "ENTRY_POINT", "evidenceIds": ["e1"]},
                      {"name": "phantom.exe", "kind": "ENTRY_POINT", "evidenceIds": ["e1"]}]
        observations = [proof("e1", "find_files", {"scope": "scan_2", "matches": [
            {"relativePath": "archiver/bin/7z.exe", "type": "FILE"},
            {"relativePath": "../phantom.exe", "type": "FILE"},
            {"relativePath": "sub/phantom.exe", "type": "DIRECTORY"}]})]
        self.assertIsNone(entry_point_check(components, observations, ["software"]))
        self.assertEqual(entry_point_check(components, observations, ["scan_2"]),
                         {"scope": "scan_2", "paths": ["archiver/bin/7z.exe"]})
        observations.append(proof("e2", "check_files", {"scope": "scan_2", "files": [
            {"relativePath": "archiver/bin/7z.exe", "state": "NOT_VERIFIED"}]}))
        self.assertIsNone(entry_point_check(components, observations, ["scan_2"]))
