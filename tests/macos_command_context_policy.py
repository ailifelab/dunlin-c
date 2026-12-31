"""用签名 Command 检查 macOS 已存压缩偏好和实际发出的上下文。"""
import json
import sys

from macos_command_product import answer, project


def run(mode):
    options = {
        'bad-ratio': dict(retainRatio=.25, headroomTokens=100),
        'bad-headroom': dict(headroomTokens=-1),
        'explicit': dict(retainRatio=.05, headroomTokens=100),
        'by-turn': {},
        'prefer-turn': dict(retainCompleteTurns=True,retainRatio=.05,headroomTokens=100),
        'prefer-ratio': dict(retainCompleteTurns=False,retainRatio=.05,headroomTokens=100),
        'bad-preference': dict(retainCompleteTurns="true"),
        'pressure': dict(retainRatio=.05, headroomTokens=24500, threshold=.9),
    }[mode]
    with project('prefs-' + mode, 32768) as case:
        path = case.state / 'settings.json'
        settings = json.loads(path.read_text())
        settings.update(theme='system', profileID='model', showReasoning=False)
        settings['context'].update(options)
        path.write_text(json.dumps(settings))
        before = path.read_bytes()
        views = []
        def respond(messages, tools):
            assert 'context_search' in tools
            views.append(messages)
            return answer('A' + 'r' * 160)
        case.respond = respond
        with case.owner():
            first = case.wait(case.follow('one', 'first-unique-' + 'z' * 13900))
            if mode.startswith('bad-'):
                assert first['state'] == 'failed' and not views and not case.summaries, first['state']
                print('PASS', mode, 'no HTTP request')
                return
            assert first['state'] == 'completed' and len(views) == 1 and not case.summaries
            second = case.wait(case.follow('two', 'second-unique-' + 'z' * 13900))
            assert second['state'] == 'completed' and len(views) == 2
        assert path.read_bytes() == before
        assert views[-1][-1]['content'].startswith('second-unique-')
        # 检查点也是一条 user 消息，只统计带有原始输入标记的完整消息。
        retained = [m['content'][:25] for m in views[-1]
                    if m['role'] == 'user' and m['content'].startswith(('first-unique-', 'second-unique-'))]
        checkpoints = [m for m in views[-1] if str(m['content']).startswith('Earlier conversation checkpoint')]
        print('VIEW', mode, len(case.summaries), len(checkpoints), retained)
        if mode in ('by-turn','prefer-turn'):
            assert not checkpoints and not case.summaries and len(retained) == 2
        else:
            assert len(checkpoints) == len(case.summaries) == 1 and len(retained) == 1
        print('PASS', mode)


if __name__ == '__main__':
    for name in sys.argv[3:] or ('bad-ratio', 'bad-headroom', 'explicit', 'pressure', 'by-turn',
                               'bad-preference', 'prefer-turn', 'prefer-ratio'):
        run(name)
