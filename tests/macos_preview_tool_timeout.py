"""回环核对目录超时、草稿预览和实际模型请求。只使用独立临时工作区。"""
import argparse
import json
from pathlib import Path
import sys
import tempfile

from desktop_budget_preview import Fixture, require, sha


def exercise(library, directory, legacy):
    fixture = Fixture(library, directory)
    try:
        # 旧工具面需要显式配置。默认工具面通过 shell 执行命令，不能为测试恢复 exec。
        options = dict(desktop_file_profile="dsh-rc3") if legacy else {}
        fixture.project = fixture.ok('projects.update', **dict(fixture.project, policy='ask'))
        policy = dict(fixture.policy, selectedLimit=16384)
        # 同一服务商的不同限制不能相互污染。恢复默认值时也要重新派生请求目录。
        for index, configured in enumerate((None, 9, 3600000, 15000, None)):
            profile = dict(fixture.profile)
            if configured is not None:
                profile['toolTimeoutMs'] = configured
            if index:
                fixture.registry = fixture.ok('config.save', revision=fixture.registry['revision'],
                                              models=[profile], providers=[])
            chat = fixture.chat('timed-' + str(index))
            question = 'Reply with one sentence. Do not call a tool.'
            before = fixture.preview(chat, question, policy=policy, **options)
            start = len(fixture.seen)
            result, _ = fixture.run(chat, question, policy=policy, **options)
            require(result['status'] == 'completed' and len(fixture.seen) == start + 1, result)
            wire = json.loads(fixture.seen[-1]['raw'])
            expected = configured or 120000
            limits = {}
            for row in wire['tools']:
                tool = row['function']
                if tool['name'] in ('exec', 'shell', 'host_exec'):
                    limits[tool['name']] = tool['parameters']['properties']['timeout_ms']['maximum']
            if legacy:
                require(limits == dict(exec=expected, shell=expected, host_exec=expected), limits)
            else:
                require("exec" not in limits and limits == dict(shell=expected, host_exec=expected), limits)
            require(before["toolCount"] == len(wire["tools"]), before["toolCount"], len(wire["tools"]))
            system = [m['content'] for m in wire['messages'] if m['role'] == 'system']
            require(len(system) == 1 and sha(system[0].encode()) == before['systemPromptHash'], '系统提示不一致')
            measured = fixture.wire_cost(wire)
            require(before['protectedInput'] == before['fullInput'] == measured,
                    configured, before['protectedInput'], before['fullInput'], measured)
            require(not fixture.approvals and not fixture.errors, fixture.approvals, fixture.errors)
            print('PASS', 'dsh-rc3' if legacy else 'default', index, 'timeout_ms', expected,
                  'input', measured, 'tools', len(wire['tools']))
    finally:
        fixture.close()


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('library', type=Path)
    args = parser.parse_args()
    if sys.platform != 'darwin':
        parser.error('本检查使用原生 macOS 宿主的工具目录')
    for legacy in (True, False):
        with tempfile.TemporaryDirectory(prefix='qa20-timeout-') as stage:
            exercise(args.library.resolve(strict=True), Path(stage), legacy)
