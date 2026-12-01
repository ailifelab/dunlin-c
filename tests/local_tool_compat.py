"""Exercise fixed developer tasks through local_tool_probe. Select cases by name."""
import json
import os
import pathlib
import subprocess
import sys
import tempfile


def shell_task(shell):
    return shell + """ -c 'printf "%s\\n" "中文 space" | grep -Fx "中文 space" > "arg file" && cat "arg file"'"""


cases = {
    'sh': (shell_task('sh'), '中文 space\n'),
    'bash': (shell_task('bash'), '中文 space\n'),
    'zsh': (shell_task('zsh'), '中文 space\n'),
    'pwsh': ("pwsh -NoProfile -Command \"Write-Output ('ok' + 42)\"", 'ok42\n'),
    'java': ('javac Job.java && java Job', '42'),
    'jvm-process': ('javac Wait.java && { java Wait & p=$!; i=0; while [ ! -f ready ] && [ "$i" -lt 100 ]; do sleep .05; i=$((i+1)); done; test -f ready || exit 7; kill "$p" && { wait "$p" 2>/dev/null; test "$?" -gt 128; } && printf stopped; }', 'stopped'),
    'kotlin': ('kotlinc Job.kt -include-runtime -d job.jar > compile.log 2>&1 || { tail -20 compile.log; exit 1; }; java -jar job.jar', '42'),
    'typescript': ('tsc --strict job.ts && node job.js', '42\n'),
    'react': ('node react.cjs', '<b>42</b>'),
    'swift': ('swiftc job.swift -o job && ./job', '42\n'),
    'xcode': ('xcodebuild -scheme App -destination "platform=macOS,arch=arm64" -derivedDataPath derived build > build.log 2>&1 && derived/Build/Products/Debug/App', '42\n'),
    'vue': ("node -e \"const Vue=require('vue');process.stdout.write(String(new Vue({data:{n:6},computed:{answer(){return this.n*7}}}).answer))\"", '42'),
    'android-resources': ('aapt package -f -M AndroidManifest.xml -I /usr/lib/android-sdk/platforms/android-23/android.jar -F resources.apk && aapt dump badging resources.apk | grep -q org.dunlin.fixture && printf packaged', 'packaged'),
    'gradle': ('GRADLE_OPTS="-Djava.io.tmpdir=." gradle --gradle-user-home "$PWD/.gradle-user" --offline --no-daemon -q runProbe 2> gradle.err || { tail -20 gradle.err; exit 1; }', '42\n'),
    'go': ('go run job.go', '42'),
    'ruby': ("ruby -e 'puts 6*7'", '42\n'),
    'cmake': ('cmake -S . -B b -G Ninja > configure.log && cmake --build b > build.log && ./b/job', '42'),
    'postgres': ("psql -XqAt -v ON_ERROR_STOP=1 -d postgres -f pg.sql", '42\n0\n'),
    'postgres-error': ('psql -XqAt -v ON_ERROR_STOP=1 -d postgres -c "SELECT missing_fixture_column"', None),
    'mysql-error': ('mysql --batch compat -e "SELECT missing_fixture_column"', None),
    'angular': ('node angular.mjs', 'b\n'),
    'mysql': ('mysql --batch --skip-column-names compat < my.sql', '42\n0\n'),
    'missing': ('dunlin_fixture_missing_7804', None),
    'bad-c': ('cc -c bad.c', None),
}
for compiler, source in [('gcc', 'job.c'), ('clang', 'job.c'), ('g++', 'job.cpp'), ('clang++', 'job.cpp')]:
    cases[compiler] = (compiler + ' ' + source + ' -o job && ./job', '42')
for python in ('python2.7', 'python3.6', 'python3.8', 'python3.10', 'python3.11', 'python3.12', 'python3.13', 'python3.14', 'python3'):
    cases[python] = (python + " -c 'import json; print(json.loads(\"[42]\")[0])'", '42\n')

sql = 'CREATE TEMPORARY TABLE vals(n INT);\n'
transaction = 'INSERT INTO vals VALUES (42); SELECT n FROM vals; ROLLBACK; SELECT COUNT(*) FROM vals;'
files = {
    'angular.mjs': "import {parseTemplate} from '@angular/compiler'; const r=parseTemplate('<b>{{6*7}}</b>', 'app.html'); if(r.errors || r.nodes.length!==1) process.exit(1); console.log(r.nodes[0].name);",
    'Package.swift': '// swift-tools-version: 5.9\nimport PackageDescription\nlet package = Package(name: "App", targets: [.executableTarget(name: "App")])',
    'build.gradle': "task runProbe { doLast { println 6*7 } }",
    'AndroidManifest.xml': '<manifest xmlns:android="http://schemas.android.com/apk/res/android" package="org.dunlin.fixture"><application android:label="Fixture"/></manifest>',
    'pg.sql': sql + 'BEGIN; ' + transaction,
    'my.sql': sql + 'START TRANSACTION; ' + transaction,
    'job.c': '#include <stdio.h>\nint main(void){printf("%d",6*7);}\n',
    'job.cpp': '#include <iostream>\nint main(){std::cout << 6*7;}\n',
    'bad.c': '#error fixture_compile_failure\n',
    'Job.java': 'class Job {public static void main(String[] args){System.out.print(6*7);}}',
    'Wait.java': 'class Wait {public static void main(String[] args) throws Exception {new java.io.File("ready").createNewFile(); Thread.sleep(30000);}}',
    'Job.kt': 'fun main(){ print(6*7) }',
    'job.ts': 'const value: number = 6*7; console.log(value);',
    'react.cjs': "const React=require('react');process.stdout.write(require('react-dom/server').renderToStaticMarkup(React.createElement('b',null,6*7)));",
    'job.go': 'package main\nimport "fmt"\nfunc main(){fmt.Print(6*7)}',
    'job.swift': 'print(6*7)',
    'CMakeLists.txt': 'cmake_minimum_required(VERSION 3.10)\nproject(probe C)\nadd_executable(job job.c)\n',
}


def run(binary, name):
    command, expected = cases[name]
    with tempfile.TemporaryDirectory(prefix='dunlin tool ') as root:
        for path, body in files.items():
            (pathlib.Path(root) / path).write_text(body, encoding='utf-8')
        if name == 'xcode':
            source = pathlib.Path(root) / 'Sources/App/main.swift'
            source.parent.mkdir(parents=True)
            source.write_text(files['job.swift'], encoding='utf-8')
        result = subprocess.run([binary, command], cwd=root, env=dict(os.environ, HOME=root),
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=70)
        diagnostics = {}
        if name == 'xcode' and (result.returncode != 0 or result.stdout != b'exit_code=0\n42\n'):
            log = pathlib.Path(root) / 'build.log'
            if log.is_file():
                diagnostics['build_log_tail'] = log.read_text(errors='replace')[-4000:]
    output = result.stdout.decode('utf-8', 'replace')
    if expected is None:
        ok = result.returncode == 1 and len(result.stdout) <= 2048
        if name == 'missing':
            ok = ok and output.startswith('exit_code=127\n') and 'dunlin_fixture_missing_7804' in output
        elif name.endswith('-error'):
            ok = ok and 'missing_fixture_column' in output
        else:
            ok = ok and 'fixture_compile_failure' in output
    else:
        ok = result.returncode == 0 and output == 'exit_code=0\n' + expected
    print(json.dumps(dict(case=name, command=command, exit=result.returncode,
                          output=output, status='pass' if ok else 'fail', **diagnostics), ensure_ascii=False), flush=True)
    return ok


if __name__ == '__main__':
    binary = os.path.abspath(sys.argv[1])
    results = [run(binary, name) for name in sys.argv[2:]]
    sys.exit(0 if results and all(results) else 1)
