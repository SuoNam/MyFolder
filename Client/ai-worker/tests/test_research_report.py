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

    def test_omits_boilerplate_but_keeps_actionable_sentence_and_real_conditions(self):
        description, _ = build_report(
            "软件用途：调整兼容笔记本的性能模式和灯效 [w1]\n"
            "使用方法：公开资料未给出明确的界面操作步骤；若提示“BIOS 不支持”，查看安装日志排查 [w12]\n"
            "使用方法：官方文档没有具体说明 [w1]\n"
            "使用方法：建议查阅官方文档 [w1]\n"
            "使用方法：从检索到的公开资料中未获取具体按钮名称，如需具体步骤，请参考官网 [w1]\n"
            "使用条件：未安装驱动时灯效不会生效；需要兼容的 BIOS [w12]",
            [{"id": "w1"}, {"id": "w12"}], [],
        )
        self.assertEqual(description.splitlines(), [
            "软件用途：调整兼容笔记本的性能模式和灯效 [w1]",
            "使用方法：若提示“BIOS 不支持”，查看安装日志排查 [w12]",
            "使用条件：未安装驱动时灯效不会生效；需要兼容的 BIOS [w12]",
        ])

    def test_concrete_tasks_and_methods_require_their_own_public_evidence(self):
        description, _ = build_report(
            "使用条件：本机已验证此插件；需要兼容的硬件 [w12]\n"
            "可做任务：通过温控曲线平衡噪声与性能 [w1]；无凭据的任务；按配置区分工作和游戏负载 [w12]\n"
            "功能与场景：通过温控曲线平衡噪声与性能 [w12]\n"
            "功能与场景：未知引用的内容 [w13]\n"
            "- **使用方法：** 选择“配置；导入”载入配置 [w1]\n"
            "使用方法：从托盘切换配置 [w12]\n"
            "软件用途：管理设备配置 [w1]",
            [{"id": "w1"}, {"id": "w12"}], [],
        )
        self.assertEqual(description.splitlines(), [
            "软件用途：管理设备配置 [w1]",
            "功能与场景：通过温控曲线平衡噪声与性能 [w1]",
            "功能与场景：按配置区分工作和游戏负载 [w12]",
            "使用方法：选择“配置；导入”载入配置 [w1]",
            "使用方法：从托盘切换配置 [w12]",
            "使用条件：需要兼容的硬件 [w12]",
        ])

    def test_useful_local_branches_get_space_without_a_flat_listing(self):
        findings = [
            ("ENTRY_POINT", "control.exe", "配置助手"),
            ("ENVIRONMENT", "performance", "性能配置载体"),
            ("EXTENSION", "lighting-profiles", "灯效配置项"),
            ("MODEL", "thermal-model", "温控识别模型"),
            ("COMPONENT", "power-control", "电源控制模块"),
            ("COMPONENT", "background-sensor", "温度传感器连接模块"),
        ]
        observations = [proof(f"e{i}", "list_files", {"entries": [
            {"name": name, "type": "FILE" if kind == "ENTRY_POINT" else "DIRECTORY"}
        ]}) for i, (kind, name, _) in enumerate(findings, 1)]
        reply = "\n".join(f"发现项：{kind} | {name} | 公开资料未给出其详情；{note} [e{i}]"
                          for i, (kind, name, note) in enumerate(findings, 1))
        description, components = build_report(reply, [], observations)
        self.assertGreater(description.count("本机发现："), 3)
        self.assertTrue(all(note in description for _, _, note in findings))
        self.assertEqual([item["description"] for item in components], [note for _, _, note in findings])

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

    def test_ordinary_local_anchor_can_only_nominate_one_real_known_entry(self):
        listing = {"scope": "scan_2", "matches": [
            {"relativePath": "archiver/bin/7z.exe", "type": "FILE"},
            {"relativePath": "archiver/bin/7z.dll", "type": "FILE"},
            {"relativePath": "archiver/bin/setup.exe", "type": "FILE"},
            {"relativePath": "archiver/bin/formats.exe", "type": "DIRECTORY"},
        ]}
        results = [proof("e1", "find_files", listing)]
        description = ("本机发现：7z.exe（找到文件） [e1]\n"
                       "本机发现：7z.dll（找到文件） [e1]\n"
                       "本机发现：setup.exe（找到文件） [e1]\n"
                       "本机发现：formats.exe（目录中发现） [e1]")
        self.assertEqual(entry_point_check([], results, ["scan_2"], description),
                         {"scope": "scan_2", "paths": ["archiver/bin/7z.exe"]})
        self.assertIsNone(entry_point_check([], results, ["software"], description))
        listing["matches"].append({"relativePath": "other/7z.exe", "type": "FILE"})
        self.assertIsNone(entry_point_check([], [proof("e1", "find_files", listing)], ["scan_2"], description))
