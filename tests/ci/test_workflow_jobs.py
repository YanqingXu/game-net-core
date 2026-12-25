# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

from __future__ import annotations

import ast
import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path


SOURCE_REPOSITORY = "YanqingXu/mini_trantor"
SOURCE_COMMIT = "3eba368475a68f677aae920d4f299b155db23d57"
EXPECTED_CTEST_TOTAL = 141
EXPECTED_THREADING_TOTAL = 113
EXPECTED_CONSUMER_TOTAL = 2
EXPECTED_EXPERIMENTAL_IO_URING_CONSUMER_TOTAL = 1
ARTIFACT_NAME = (
    "ci-evidence-${{ github.job }}-${{ github.sha }}-"
    "${{ github.run_id }}-${{ github.run_attempt }}"
)
AGGREGATE_ARTIFACT_NAME = (
    "ci-evidence-set-${{ github.sha }}-${{ github.run_id }}-${{ github.run_attempt }}"
)
LINUX_BUILD = "python3 tools/run_linux_ci_build.py build"
LINUX_PREFLIGHT_NAME = (
    "ci-linux-build-preflight-${{ github.job }}-${{ github.sha }}-"
    "${{ github.run_id }}-${{ github.run_attempt }}"
)


@dataclass(frozen=True)
class JobContract:
    interpreter: str
    timeout_minutes: int
    test_dir: str
    config: str | None
    configure_step: str
    build_step: str
    test_step: str
    test_timeout: int
    junit_paths: tuple[str, ...]
    manifest_command_count: int
    package_step: str | None = None
    threading_inventory: bool = False
    fuzz: bool = False


JOB_CONTRACTS = {
    "linux-cmake": JobContract(
        "python3",
        30,
        "build",
        None,
        "Configure",
        "Build",
        "Test",
        60,
        (
            "ci-evidence/ctest-junit.xml",
            "ci-evidence/io-uring-experimental-junit.xml",
            "ci-evidence/install-consumer-junit.xml",
            "ci-evidence/experimental-io-uring-install-consumer-junit.xml",
        ),
        21,
        package_step="Install and verify package consumer",
    ),
    "linux-asan-ubsan": JobContract(
        "python3",
        45,
        "build-asan",
        None,
        "Configure",
        "Build",
        "Test",
        60,
        (
            "ci-evidence/ctest-junit.xml",
            "ci-evidence/io-uring-asan-junit.xml",
        ),
        15,
        fuzz=True,
    ),
    "linux-tsan": JobContract(
        "python3",
        45,
        "build-tsan",
        None,
        "Configure",
        "Build",
        "Test",
        60,
        ("ci-evidence/ctest-junit.xml",),
        4,
        threading_inventory=True,
    ),
    "linux-release": JobContract(
        "python3",
        30,
        "build-release",
        None,
        "Configure",
        "Build",
        "Test",
        60,
        ("ci-evidence/ctest-junit.xml",),
        9,
    ),
    "windows-msvc": JobContract(
        "python",
        45,
        "build-windows",
        "Debug",
        "Configure",
        "Build",
        "Test",
        30,
        ("ci-evidence/ctest-junit.xml", "ci-evidence/install-consumer-junit.xml"),
        9,
        package_step="Install and verify package consumer",
    ),
    "windows-msvc-release": JobContract(
        "python",
        45,
        "build-windows-release",
        "Release",
        "Configure Release",
        "Build Release",
        "Test Release",
        30,
        ("ci-evidence/ctest-junit.xml", "ci-evidence/install-consumer-junit.xml"),
        13,
        package_step="Install and verify Release package consumer",
    ),
}

PROVENANCE_JOBS = tuple(
    (job_name, contract.interpreter) for job_name, contract in JOB_CONTRACTS.items()
)


def require(text: str, needle: str) -> None:
    assert needle in text, f"missing workflow fragment: {needle}"


def job_block(workflow: str, job_name: str) -> str:
    match = re.search(
        rf"(?ms)^  {re.escape(job_name)}:\n(?P<body>.*?)(?=^  [a-z0-9_-]+:\n|\Z)",
        workflow,
    )
    assert match is not None, f"missing workflow job: {job_name}"
    return match.group(0)


def step_block(job: str, step_name: str) -> str:
    match = re.search(
        rf"(?ms)^      - name: {re.escape(step_name)}\n(?P<body>.*?)(?=^      - name: |\Z)",
        job,
    )
    assert match is not None, f"missing workflow step: {step_name}"
    return match.group(0)


def verify_prestudy_and_preflight_guards(workflow: str) -> None:
    """Every producer checks the guard behavior without running prototypes."""
    for job_name, contract in JOB_CONTRACTS.items():
        guards = step_block(job_block(workflow, job_name), "Check repository guards")
        commands = [line.strip() for line in guards.splitlines()]
        required_commands = (
            f"{contract.interpreter} tests/cmake/test_hot_path_benchmark_contract.py",
            f"{contract.interpreter} tests/cmake/test_hot_path_preflight.py",
            f"{contract.interpreter} tests/ci/test_prestudy_workflow.py",
        )
        for command in required_commands:
            assert commands.count(command) == 1, (
                f"{job_name} must execute exactly once: {command}"
            )
        positions = [commands.index(command) for command in required_commands]
        assert positions == sorted(positions), (
            f"{job_name} must check preflight and prestudy after the benchmark contract"
        )
        assert "tests/ci/run_prestudy_contracts.py" not in guards, (
            f"{job_name} repository guards must not build or run prestudy prototypes"
        )


def verify_runner_routing(workflow: str) -> None:
    """Evaluate each real runs-on expression for hosted/dedicated and fork cases."""
    def evaluate(expression: str, context: dict[str, str]):
        for variable, value in context.items():
            expression = expression.replace(variable, repr(value))
        tree = ast.parse(expression.replace("&&", " and ").replace("||", " or "), mode="eval")

        def visit(node):
            if isinstance(node, ast.Constant) and isinstance(node.value, str):
                return node.value
            if isinstance(node, ast.Compare) and len(node.ops) == 1:
                left, right = visit(node.left), visit(node.comparators[0])
                if isinstance(node.ops[0], ast.Eq):
                    return left == right
                if isinstance(node.ops[0], ast.NotEq):
                    return left != right
            if isinstance(node, ast.BoolOp):
                result = visit(node.values[0])
                for value in node.values[1:]:
                    if isinstance(node.op, ast.And):
                        result = visit(value) if result else result
                    elif isinstance(node.op, ast.Or):
                        result = result if result else visit(value)
                    else:
                        raise AssertionError("unsupported runner boolean operator")
                return result
            raise AssertionError(f"unsupported runner expression: {ast.dump(node)}")

        return visit(tree.body)

    for job_name in (*JOB_CONTRACTS, "ci-evidence-set"):
        job = job_block(workflow, job_name)
        match = re.search(
            r"runs-on: >-\s*\$\{\{ fromJSON\((.*?)\) \}\}", job, re.DOTALL,
        )
        assert match is not None, f"missing runner expression: {job_name}"
        expression = " ".join(match.group(1).split())
        windows = job_name.startswith("windows-")
        hosted = ["windows-latest"] if windows else ["ubuntu-24.04"]
        dedicated = ["self-hosted", "windows", "x64", "gamenet-windows"] if windows else [
            "self-hosted", "linux", "x64", "gamenet-endurance",
        ]
        for mode in ("", "hosted", "self-hosted", "invalid"):
            for event in ("push", "workflow_dispatch", "pull_request"):
                for same_repository in (False, True):
                    actual = json.loads(evaluate(expression, {
                        "vars.GAMENET_CI_RUNNER_MODE": mode,
                        "github.event_name": event,
                        "github.event.pull_request.head.repo.full_name":
                            "owner/repo" if same_repository else "fork/repo",
                        "github.repository": "owner/repo",
                    }))
                    expected = dedicated if mode == "self-hosted" and (
                        event != "pull_request" or same_repository
                    ) else hosted
                    assert actual == expected, (job_name, mode, event, same_repository, actual)
        if windows:
            bootstrap = step_block(job, "Bootstrap self-hosted Windows tool paths")
            condition = re.search(r"if: >-\s*(.*?)\n        shell:", bootstrap, re.DOTALL)
            assert condition is not None
            expression = " ".join(condition.group(1).split())
            for mode, same_repository in (("hosted", True), ("", True), ("self-hosted", False), ("self-hosted", True)):
                actual = evaluate(expression, {
                    "vars.GAMENET_CI_RUNNER_MODE": mode,
                    "github.event_name": "pull_request",
                    "github.event.pull_request.head.repo.full_name":
                        "owner/repo" if same_repository else "fork/repo",
                    "github.repository": "owner/repo",
                })
                assert actual is (mode == "self-hosted" and same_repository)


def verify_manifest_writer(repo_root: Path) -> None:
    writer = repo_root / "tools" / "write_ci_evidence.py"
    assert writer.is_file(), f"missing CI evidence writer: {writer}"
    checkout_sha = subprocess.run(
        ["git", "rev-parse", "--verify", "HEAD"],
        cwd=repo_root,
        check=True,
        stdout=subprocess.PIPE,
        text=True,
        encoding="utf-8",
    ).stdout.strip()
    command = "ctest --test-dir build --timeout 60 --output-junit ci-evidence/ctest-junit.xml"

    def run_writer(
        *,
        event_name: str,
        github_sha: str,
        candidate_sha: str,
        merge_sha: str,
        pr_head_sha: str | None,
        artifact_name: str,
    ) -> tuple[subprocess.CompletedProcess[str], dict[str, object] | None, bytes]:
        with tempfile.TemporaryDirectory(prefix="gamenet-ci-evidence-") as temporary:
            evidence_root = Path(temporary) / "evidence"
            evidence_root.mkdir()
            toolchain = evidence_root / "toolchain.txt"
            toolchain.write_bytes(b"cmake version fixture\n")
            output = evidence_root / "manifest.json"
            environment = os.environ.copy()
            environment.update(
                {
                    "GITHUB_SHA": github_sha,
                    "GITHUB_RUN_ID": "456",
                    "GITHUB_RUN_ATTEMPT": "3",
                    "GITHUB_JOB": "linux-cmake",
                    "GITHUB_WORKFLOW": "ci",
                    "GITHUB_REF": "refs/pull/7/merge" if event_name == "pull_request" else "refs/heads/main",
                    "GITHUB_EVENT_NAME": event_name,
                    "GITHUB_REPOSITORY": "YanqingXu/game-net-core",
                    "GAMENET_CI_CANDIDATE_SHA": candidate_sha,
                    "GAMENET_CI_MERGE_OR_CURRENT_SHA": merge_sha,
                    "GAMENET_CI_STATUS": "success",
                    "RUNNER_OS": "Windows",
                    "RUNNER_ARCH": "X64",
                }
            )
            if pr_head_sha is None:
                environment.pop("GAMENET_CI_PR_HEAD_SHA", None)
            else:
                environment["GAMENET_CI_PR_HEAD_SHA"] = pr_head_sha
            result = subprocess.run(
                [
                    sys.executable,
                    str(writer),
                    "--evidence-root",
                    str(evidence_root),
                    "--output",
                    str(output),
                    "--artifact-name",
                    artifact_name,
                    "--require-canonical-artifact-name",
                    "--command",
                    command,
                ],
                cwd=repo_root,
                env=environment,
                check=False,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                encoding="utf-8",
                errors="replace",
            )
            manifest = json.loads(output.read_text(encoding="utf-8")) if output.exists() else None
            return result, manifest, toolchain.read_bytes()

    candidate_sha = "1" * 40
    artifact_name = f"ci-evidence-linux-cmake-{checkout_sha}-456-3"
    result, manifest, toolchain_bytes = run_writer(
        event_name="pull_request",
        github_sha=checkout_sha,
        candidate_sha=candidate_sha,
        merge_sha=checkout_sha,
        pr_head_sha=candidate_sha,
        artifact_name=artifact_name,
    )
    assert result.returncode == 0, result.stderr
    assert manifest is not None
    assert manifest["schema"] == "gamenet.ci_evidence.v1"
    assert manifest["checkout_sha"] == checkout_sha
    assert manifest["candidate_sha"] == candidate_sha
    assert manifest["github_sha"] == checkout_sha
    assert manifest["pr_head_sha"] == candidate_sha
    assert manifest["merge_or_current_sha"] == checkout_sha
    assert manifest["run_id"] == "456"
    assert manifest["run_attempt"] == 3
    assert manifest["job"] == "linux-cmake"
    assert manifest["workflow"] == "ci"
    assert manifest["ref"] == "refs/pull/7/merge"
    assert manifest["status"] == "success"
    assert manifest["pre_upload_status"] == "success"
    assert manifest["status_scope"] == "job_before_evidence_upload"
    assert manifest["runner"] == {"os": "Windows", "arch": "X64"}
    assert manifest["artifact_name"] == artifact_name
    assert manifest["commands"] == [command]
    assert re.fullmatch(r"\d{4}-\d{2}-\d{2}", manifest["date_utc"])
    assert manifest["generated_at_utc"].endswith("Z")
    assert manifest["evidence_files"] == [
        {
            "path": "toolchain.txt",
            "bytes": len(toolchain_bytes),
            "sha256": hashlib.sha256(toolchain_bytes).hexdigest(),
        }
    ]

    result, push_manifest, _ = run_writer(
        event_name="push",
        github_sha=checkout_sha,
        candidate_sha=checkout_sha,
        merge_sha=checkout_sha,
        pr_head_sha=None,
        artifact_name=artifact_name,
    )
    assert result.returncode == 0, result.stderr
    assert push_manifest is not None and push_manifest["candidate_sha"] == checkout_sha

    negative_cases = (
        (
            "checkout SHA must equal GITHUB_SHA",
            dict(
                event_name="push",
                github_sha="2" * 40,
                candidate_sha="2" * 40,
                merge_sha="2" * 40,
                pr_head_sha=None,
                artifact_name=f"ci-evidence-linux-cmake-{'2' * 40}-456-3",
            ),
        ),
        (
            "merge/current SHA must equal GITHUB_SHA",
            dict(
                event_name="push",
                github_sha=checkout_sha,
                candidate_sha=checkout_sha,
                merge_sha="2" * 40,
                pr_head_sha=None,
                artifact_name=artifact_name,
            ),
        ),
        (
            "candidate SHA must equal PR head SHA",
            dict(
                event_name="pull_request",
                github_sha=checkout_sha,
                candidate_sha="1" * 40,
                merge_sha=checkout_sha,
                pr_head_sha="2" * 40,
                artifact_name=artifact_name,
            ),
        ),
        (
            "non-PR candidate SHA must equal GITHUB_SHA",
            dict(
                event_name="workflow_dispatch",
                github_sha=checkout_sha,
                candidate_sha="1" * 40,
                merge_sha=checkout_sha,
                pr_head_sha=None,
                artifact_name=artifact_name,
            ),
        ),
        (
            "artifact name must include job, GITHUB_SHA, run id, and run attempt",
            dict(
                event_name="push",
                github_sha=checkout_sha,
                candidate_sha=checkout_sha,
                merge_sha=checkout_sha,
                pr_head_sha=None,
                artifact_name=f"ci-evidence-linux-cmake-{checkout_sha}-456",
            ),
        ),
    )
    for expected_error, arguments in negative_cases:
        negative, _, _ = run_writer(**arguments)
        assert negative.returncode != 0, f"writer accepted invalid evidence identity: {expected_error}"
        assert expected_error in negative.stderr, negative.stderr


def verify_evidence_set_verifier(repo_root: Path) -> None:
    verifier = repo_root / "tools" / "verify_ci_evidence_set.py"
    assert verifier.is_file(), f"missing CI evidence-set verifier: {verifier}"
    verifier_text = verifier.read_text(encoding="utf-8")
    require(verifier_text, "stat::number_of_executed_units")
    require(verifier_text, "ASan libFuzzer execution count mismatch")
    require(verifier_text, "#1000")
    expected_jobs = tuple(JOB_CONTRACTS)
    consumer_jobs = {"linux-cmake", "windows-msvc", "windows-msvc-release"}
    github_sha = "a" * 40
    candidate_sha = "b" * 40

    def write_inventory(path: Path, total: int, *, main: bool) -> list[str]:
        names = [f"contract.synthetic.test_{index:03d}" for index in range(total)]
        tests = [
            {
                "name": name,
                "labels": ["contract", "threading"] if main and index < EXPECTED_THREADING_TOTAL else ["contract"],
            }
            for index, name in enumerate(names)
        ]
        if not main:
            if total == EXPECTED_CONSUMER_TOTAL:
                names = [
                    "gamenet.install_consumer",
                    "gamenet.provisional_install_consumer",
                ]
            else:
                assert total == EXPECTED_EXPERIMENTAL_IO_URING_CONSUMER_TOTAL
                names = ["gamenet.experimental_io_uring_install_consumer"]
            tests = [{"name": name, "labels": []} for name in names]
        document = {
            "schema": "gamenet.ctest_inventory.v1",
            "generated_at_utc": "2026-07-11T00:00:00Z",
            "command": ["ctest", "--show-only=json-v1"],
            "total": len(names),
            "expected_total": len(names),
            "label_counts": {"threading": EXPECTED_THREADING_TOTAL} if main else {},
            "expected_label_counts": {},
            "tests": tests,
        }
        path.write_text(json.dumps(document, indent=2) + "\n", encoding="utf-8")
        return names

    def write_junit(path: Path, names: list[str]) -> None:
        cases = "".join(
            f'  <testcase name="{name}" classname="{name}" time="0.001" status="run" />\n'
            for name in names
        )
        path.write_text(
            '<?xml version="1.0" encoding="UTF-8"?>\n'
            f'<testsuite name="synthetic" tests="{len(names)}" failures="0" errors="0" skipped="0">\n'
            f"{cases}</testsuite>\n",
            encoding="utf-8",
        )

    def create_fixture(root: Path, scenario: str = "positive") -> None:
        jobs = expected_jobs[:-1] if scenario == "missing-job" else expected_jobs
        for job in jobs:
            artifact_name = f"ci-evidence-{job}-{github_sha}-456-3"
            artifact = root / artifact_name
            artifact.mkdir(parents=True)
            (artifact / "toolchain.txt").write_text("synthetic toolchain\n", encoding="utf-8")
            main_total = (
                EXPECTED_CTEST_TOTAL - 1
                if scenario == "inventory-total" and job == "linux-release"
                else EXPECTED_CTEST_TOTAL
            )
            main_names = write_inventory(artifact / "ctest-inventory.json", main_total, main=True)
            selected_names = main_names[:EXPECTED_THREADING_TOTAL] if job == "linux-tsan" else main_names
            if job == "linux-tsan":
                inventory = json.loads((artifact / "ctest-inventory.json").read_text(encoding="utf-8"))
                inventory["expected_label_counts"] = {"threading": EXPECTED_THREADING_TOTAL}
                (artifact / "ctest-inventory.json").write_text(
                    json.dumps(inventory, indent=2) + "\n", encoding="utf-8"
                )
            if scenario == "junit-count" and job == "linux-release":
                selected_names = selected_names[:-1]
            write_junit(artifact / "ctest-junit.xml", selected_names)
            (artifact / "ctest.log").write_text("100% tests passed\n", encoding="utf-8")

            if (job in {"linux-release", "windows-msvc-release"}
                    and scenario not in {"legacy", "missing-both-gateways"}
                    and not (scenario == "missing-gateway" and job == "linux-release")):
                gateway = artifact / "gateway"
                gateway.mkdir()
                names = [
                    "gateway.owners", "gateway.framing", "gateway.binding", "gateway.idle",
                    "gateway.queued", "gateway.handler", "gateway.management",
                    "gateway.owner", "gateway.plan", "gateway.dispatch",
                    "gateway.slow-reader", "gateway.queue-tcp", "gateway.queue-limits",
                    "gateway.broadcast-limits", "gateway.handoff",
                    "gateway.drain-empty", "gateway.drain-idle", "gateway.drain-output",
                    "gateway.timeout", "gateway.upgrade", "gateway.pending-stop",
                    "gateway.rebind-stop", "gateway.interrupted",
                ]
                for generation, count in (("gw1", 4), ("gw2", 10), ("gw3", 15)):
                    if scenario in {f"{generation}-archive", f"{generation}-only"}:
                        names = names[:count]
                if scenario == "mixed-gateway" and job == "linux-release":
                    names = names[:15]
                if scenario == "partial-gateway":
                    names.pop()
                if scenario == "wrong-gateway-case" and job == "windows-msvc-release":
                    names[-1] = "gateway.unrelated"
                write_junit(gateway / "junit.xml", names)
                if scenario == "gateway-not-run":
                    report = gateway / "junit.xml"
                    report.write_text(
                        report.read_text(encoding="utf-8").replace('status="run"', 'status="notrun"', 1),
                        encoding="utf-8",
                    )
                if scenario != "missing-gateway-log":
                    (gateway / "ctest.log").write_text("100% tests passed\n", encoding="utf-8")

            if job in consumer_jobs and not (scenario == "missing-consumer" and job == "windows-msvc-release"):
                consumer_names = write_inventory(
                    artifact / "install-consumer-inventory.json",
                    EXPECTED_CONSUMER_TOTAL,
                    main=False,
                )
                write_junit(artifact / "install-consumer-junit.xml", consumer_names)
                (artifact / "install-consumer-ctest.log").write_text(
                    "100% tests passed\n", encoding="utf-8"
                )

            if job == "linux-cmake" and scenario != "missing-experimental-consumer":
                experimental_names = write_inventory(
                    artifact / "experimental-io-uring-install-consumer-inventory.json",
                    EXPECTED_EXPERIMENTAL_IO_URING_CONSUMER_TOTAL,
                    main=False,
                )
                write_junit(
                    artifact / "experimental-io-uring-install-consumer-junit.xml",
                    experimental_names,
                )
                (artifact / "experimental-io-uring-install-consumer-ctest.log").write_text(
                    "100% tests passed\n", encoding="utf-8"
                )
                (artifact / "default-experimental-component-rejection.log").write_text(
                    "GameNetCore experimental_io_uring component unavailable\n",
                    encoding="utf-8",
                )

            if job == "linux-asan-ubsan":
                fuzz = artifact / "fuzz"
                (fuzz / "corpus").mkdir(parents=True)
                fuzz_executions = 999 if scenario == "fuzz-short-run" else 1000
                fuzz_done_marker = 999 if scenario == "fuzz-missing-done-marker" else 1000
                (fuzz / "fuzzer.log").write_text(
                    f"#{fuzz_done_marker} DONE cov: 1 ft: 1 corp: 1/4b\n"
                    f"Done {fuzz_executions} runs in 1 second(s)\n"
                    f"stat::number_of_executed_units: {fuzz_executions}\n",
                    encoding="utf-8",
                )
                (fuzz / "packet_framer.dict").write_text('empty="\\x00"\n', encoding="utf-8")
                (fuzz / "corpus" / "seed").write_bytes(b"\x00\x00\x00\x00")

            evidence_files = []
            for path in sorted(artifact.rglob("*"), key=lambda item: item.as_posix()):
                if path.is_file():
                    evidence_files.append(
                        {
                            "path": path.relative_to(artifact).as_posix(),
                            "bytes": path.stat().st_size,
                            "sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
                        }
                    )
            job_candidate = "c" * 40 if scenario == "identity-mismatch" and job == "windows-msvc-release" else candidate_sha
            manifest = {
                "schema": "gamenet.ci_evidence.v1",
                "generated_at_utc": "2026-07-11T00:00:00Z",
                "date_utc": "2026-07-11",
                "checkout_sha": github_sha,
                "status": "success",
                "pre_upload_status": "success",
                "status_scope": "job_before_evidence_upload",
                "candidate_sha": job_candidate,
                "github_sha": github_sha,
                "pr_head_sha": job_candidate,
                "merge_or_current_sha": github_sha,
                "run_id": "456",
                "run_attempt": 3,
                "job": job,
                "workflow": "ci",
                "ref": "refs/pull/7/merge",
                "event_name": "pull_request",
                "repository": "YanqingXu/game-net-core",
                "runner": {"os": "Linux", "arch": "X64"},
                "artifact_name": artifact_name,
                "commands": ["ctest --output-junit ci-evidence/ctest-junit.xml"],
                "evidence_files": evidence_files,
            }
            (artifact / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
            if scenario == "corrupt-hash" and job == "linux-cmake":
                (artifact / "ctest.log").write_text("corrupted after manifest\n", encoding="utf-8")

    def run_verifier(scenario: str) -> tuple[subprocess.CompletedProcess[str], dict[str, object] | None]:
        with tempfile.TemporaryDirectory(prefix="gamenet-ci-evidence-set-") as temporary:
            temporary_root = Path(temporary)
            input_root = temporary_root / "producers"
            input_root.mkdir()
            output = temporary_root / "aggregate" / "manifest.json"
            create_fixture(input_root, scenario)
            archived = scenario in {"legacy", "gw1-archive", "gw2-archive", "gw3-archive", "mixed-gateway"}
            result = subprocess.run(
                [
                    sys.executable,
                    str(verifier),
                    *([] if archived else ["--require-gateway"]),
                    "--input-root",
                    str(input_root),
                    "--output",
                    str(output),
                ],
                cwd=repo_root,
                check=False,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                encoding="utf-8",
                errors="replace",
            )
            aggregate = json.loads(output.read_text(encoding="utf-8")) if output.exists() else None
            return result, aggregate

    positive, aggregate = run_verifier("positive")
    assert positive.returncode == 0, positive.stderr
    assert aggregate is not None
    assert aggregate["schema"] == "gamenet.ci_evidence_set.v1"
    assert aggregate["status"] == "success"
    assert aggregate["github_sha"] == github_sha
    assert aggregate["candidate_sha"] == candidate_sha
    assert aggregate["run_id"] == "456"
    assert aggregate["run_attempt"] == 3
    assert aggregate["expected_jobs"] == list(expected_jobs)
    assert [producer["job"] for producer in aggregate["producers"]] == list(expected_jobs)
    assert all(len(producer["producer_manifest_sha256"]) == 64 for producer in aggregate["producers"])
    assert next(
        producer for producer in aggregate["producers"] if producer["job"] == "linux-tsan"
    )["executed_tests"] == EXPECTED_THREADING_TOTAL
    assert next(
        producer for producer in aggregate["producers"] if producer["job"] == "linux-asan-ubsan"
    )["fuzz_executed_units"] == 1000
    assert all(
        producer["consumer_executed_tests"] == EXPECTED_CONSUMER_TOTAL
        for producer in aggregate["producers"]
        if producer["job"] in consumer_jobs
    )
    assert next(
        producer for producer in aggregate["producers"] if producer["job"] == "linux-cmake"
    )["experimental_consumer_executed_tests"] == EXPECTED_EXPERIMENTAL_IO_URING_CONSUMER_TOTAL
    assert {
        p["job"]: p["gateway_executed_tests"] for p in aggregate["producers"]
        if "gateway_executed_tests" in p
    } == {"linux-release": 23, "windows-msvc-release": 23}
    legacy, archived = run_verifier("legacy")
    assert legacy.returncode == 0 and archived is not None, legacy.stderr
    assert all("gateway_executed_tests" not in p for p in archived["producers"])
    for generation, count in (("gw1-archive", 4), ("gw2-archive", 10), ("gw3-archive", 15)):
        result, archive = run_verifier(generation)
        assert result.returncode == 0 and archive is not None, result.stderr
        assert {
            p["job"]: p["gateway_executed_tests"] for p in archive["producers"]
            if "gateway_executed_tests" in p
        } == {"linux-release": count, "windows-msvc-release": count}

    negative_cases = {
        "gw1-only": "missing current gateway cases",
        "gw2-only": "missing current gateway cases",
        "gw3-only": "missing current gateway cases",
        "mixed-gateway": "mixed gateway generations",
        "partial-gateway": "unexpected gateway test selection",
        "missing-both-gateways": "missing gateway evidence",
        "missing-gateway": "missing gateway evidence",
        "wrong-gateway-case": "unexpected gateway test selection",
        "gateway-not-run": "JUnit test did not run",
        "missing-gateway-log": "incomplete gateway evidence",
        "missing-job": "exactly six producer artifact directories",
        "identity-mismatch": "one run/attempt/SHA identity",
        "corrupt-hash": "mismatch for evidence file",
        "junit-count": "unexpected JUnit test count",
        "inventory-total": "unexpected inventory total",
        "missing-consumer": "missing install-consumer evidence",
        "missing-experimental-consumer": "missing experimental io_uring install-consumer evidence",
        "fuzz-short-run": "ASan libFuzzer execution count mismatch",
        "fuzz-missing-done-marker": "ASan libFuzzer log lacks the exact #1000 DONE marker",
    }
    for scenario, expected_error in negative_cases.items():
        result, invalid_aggregate = run_verifier(scenario)
        assert result.returncode != 0, f"evidence-set verifier accepted negative fixture: {scenario}"
        assert invalid_aggregate is None
        assert expected_error in result.stderr, result.stderr


def verify_job_evidence_contract(job_name: str, job: str, contract: JobContract) -> None:
    assert job.count("- name: Record toolchain evidence") == 1
    assert job.count("- name: Verify CTest inventory") == 1
    assert job.count("- name: Write CI evidence manifest") == 1
    assert job.count("- name: Upload CI evidence") == 1
    require(job, f"timeout-minutes: {contract.timeout_minutes}")

    toolchain = step_block(job, "Record toolchain evidence")
    require(toolchain, "ci-evidence/toolchain.txt")
    require(toolchain, "cmake --version")
    require(toolchain, "ctest --version")
    require(toolchain, f"{contract.interpreter} --version")
    if contract.interpreter == "python3":
        require(toolchain, "set -euo pipefail")
        require(toolchain, "2>&1 | tee ci-evidence/toolchain.txt")
        require(toolchain, "c++ --version")
    else:
        require(toolchain, "Tee-Object -FilePath ci-evidence/toolchain.txt")
        require(toolchain, "vswhere.exe")

    configure = step_block(job, contract.configure_step)
    inventory = step_block(job, "Verify CTest inventory")
    build = step_block(job, contract.build_step)
    test = step_block(job, contract.test_step)
    manifest = step_block(job, "Write CI evidence manifest")
    upload = step_block(job, "Upload CI evidence")
    report = step_block(job, "Report CI evidence upload")
    if contract.interpreter == "python3":
        require(toolchain, "python3 tools/run_linux_ci_build.py preflight")
        preflight = step_block(job, "Retain Linux build preflight")
        require(preflight, f"name: {LINUX_PREFLIGHT_NAME}")
        require(preflight, "ci-evidence/toolchain.txt")
        require(preflight, "ci-evidence/linux-build/preflight.json")
        require(preflight, "uses: actions/upload-artifact@v4")
        require(preflight, "if-no-files-found: error")
        require(preflight, "retention-days: 7")
        require(preflight, "continue-on-error: ${{ env.GAMENET_CI_ARTIFACT_POLICY == 'best-effort' }}")
        assert job.index(toolchain) < job.index(preflight) < job.index(configure)
        require(build, f"run: {LINUX_BUILD} {contract.test_dir}")
        require(manifest, f"--command '{LINUX_BUILD} {contract.test_dir}'")
        assert "cmake --build" not in job, f"{job_name} bypasses the bounded build driver"
        if job_name == "linux-cmake":
            require(job, "python3 tests/ci/test_linux_ci_build.py")

    require(inventory, f"{contract.interpreter} tools/verify_ctest_inventory.py")
    require(inventory, f"--test-dir {contract.test_dir}")
    require(inventory, f"--expected-total {EXPECTED_CTEST_TOTAL}")
    require(inventory, "--output ci-evidence/ctest-inventory.json")
    if contract.config is not None:
        require(inventory, f"--config {contract.config}")
        require(test, f"-C {contract.config}")
    if contract.threading_inventory:
        require(inventory, f"--expect-label threading={EXPECTED_THREADING_TOTAL}")
        require(test, "-L threading")
    else:
        assert "--expect-label" not in inventory, f"unexpected label gate in {job_name}"

    require(test, "--output-on-failure")
    require(test, f"--timeout {contract.test_timeout}")
    require(test, '--output-junit "')
    require(test, "ci-evidence/ctest-junit.xml")
    require(test, '--output-log "')
    require(test, "ci-evidence/ctest.log")

    assert manifest.startswith("      - name: Write CI evidence manifest\n        if: always()")
    require(manifest, "GAMENET_CI_CANDIDATE_SHA")
    require(manifest, "GAMENET_CI_PR_HEAD_SHA")
    require(manifest, "GAMENET_CI_MERGE_OR_CURRENT_SHA")
    require(manifest, "GAMENET_CI_STATUS")
    require(manifest, f"{contract.interpreter} tools/write_ci_evidence.py")
    require(manifest, "--evidence-root ci-evidence")
    require(manifest, "--output ci-evidence/manifest.json")
    require(manifest, f"--artifact-name '{ARTIFACT_NAME}'")
    require(manifest, "--require-canonical-artifact-name")
    assert manifest.count("--artifact-name") == 1
    assert manifest.count("--command '") == contract.manifest_command_count
    if job_name in {"linux-release", "windows-msvc-release"}:
        gateway = step_block(job, "Verify installed TCP gateway")
        command = (
            f"{contract.interpreter} tools/run_gateway_consumer.py "
            f"--prefix {contract.test_dir}/_install --evidence-dir ci-evidence/gateway"
        )
        command += (
            " --linux-ci" if job_name == "linux-release"
            else ' --generator "Visual Studio 18 2026" --architecture x64'
        )
        require(gateway, f"run: {command}")
        require(manifest, f"--command '{command}'")
        assert job.index("cmake --install ") < job.index(gateway) < job.index(manifest)

    assert upload.startswith("      - name: Upload CI evidence\n")
    require(upload, "id: ci-evidence-upload")
    require(upload, "if: always()")
    require(
        upload,
        "continue-on-error: ${{ env.GAMENET_CI_ARTIFACT_POLICY == 'best-effort' }}",
    )
    require(upload, "uses: actions/upload-artifact@v4")
    require(upload, f"name: {ARTIFACT_NAME}")
    require(upload, "path: ci-evidence/")
    require(upload, "if-no-files-found: error")
    require(upload, "retention-days: 7")
    require(report, "if: always()")
    require(
        report,
        "GAMENET_CI_ARTIFACT_OUTCOME: ${{ steps.ci-evidence-upload.outcome }}",
    )
    require(report, "GAMENET_CI_ARTIFACT_POLICY")
    require(report, "best-effort")
    require(report, "no retained artifact may be claimed")
    if contract.interpreter == "python":
        require(report, "shell: pwsh")
        require(report, "$env:GITHUB_STEP_SUMMARY")
    else:
        require(report, '${GITHUB_STEP_SUMMARY}')
    for junit_path in contract.junit_paths:
        require(job, junit_path)
    assert job.count("--output-junit") == 2 * len(contract.junit_paths), (
        f"{job_name} must record each JUnit command in the workflow and manifest exactly once"
    )
    assert job.count("--output-log") == 2 * len(contract.junit_paths), (
        f"{job_name} must record each raw CTest log command in the workflow and manifest exactly once"
    )

    assert job.index(configure) < job.index(inventory) < job.index(build) < job.index(test)
    if contract.package_step is not None:
        package = step_block(job, contract.package_step)
        require(package, f"{contract.interpreter} tools/verify_ctest_inventory.py")
        require(package, "--expected-total 2")
        require(package, "--output ci-evidence/install-consumer-inventory.json")
        if contract.config is not None:
            require(package, f"--config {contract.config}")
        require(package, "--output-junit")
        require(package, "--output-log")
        require(package, "--timeout 60")
        build_command = LINUX_BUILD if contract.interpreter == "python3" else "cmake --build"
        assert package.index("tools/verify_ctest_inventory.py") < package.index(build_command)
        assert job.index(test) < job.index(package) < job.index(manifest)
    if contract.fuzz:
        fuzz = step_block(job, "Run PacketFramer libFuzzer smoke")
        require(fuzz, "set -euo pipefail")
        require(fuzz, "cmake -E copy_directory tests/fuzz/corpus/packet_framer build-fuzz/corpus/packet_framer")
        require(fuzz, "cmake -E copy_directory build-fuzz/corpus/packet_framer ci-evidence/fuzz/corpus")
        require(fuzz, "ci-evidence/fuzz/corpus")
        require(fuzz, "-dict=ci-evidence/fuzz/packet_framer.dict")
        require(fuzz, "-artifact_prefix=ci-evidence/fuzz/artifacts/")
        require(fuzz, "-seed=424242")
        require(fuzz, "-print_final_stats=1")
        require(fuzz, "-runs=1000")
        assert "-max_total_time" not in fuzz
        require(fuzz, "2>&1 | tee ci-evidence/fuzz/fuzzer.log")
        assert job.index(test) < job.index(fuzz) < job.index(manifest)
    assert job.index(manifest) < job.index(upload) < job.index(report)


def main() -> None:
    repo_root = Path(__file__).resolve().parents[2]
    workflow = (repo_root / ".github" / "workflows" / "ci.yml").read_text(encoding="utf-8")
    verify_prestudy_and_preflight_guards(workflow)
    for job_name, contract in JOB_CONTRACTS.items():
        original_job = job_block(workflow, job_name)
        for guard_path in (
            "tests/cmake/test_hot_path_preflight.py",
            "tests/ci/test_prestudy_workflow.py",
        ):
            command = f"          {contract.interpreter} {guard_path}\n"
            changed_job = original_job.replace(command, "", 1)
            assert changed_job != original_job
            try:
                verify_prestudy_and_preflight_guards(
                    workflow.replace(original_job, changed_job, 1)
                )
            except AssertionError:
                pass
            else:
                raise AssertionError(f"{job_name} accepted missing guard: {guard_path}")
    verify_runner_routing(workflow)
    # The former trusted-Windows-only predicate must fail the actual routing
    # truth table, even though the Linux jobs still contain the mode variable.
    before_windows, windows_tail = workflow.split("  windows-msvc:\n", 1)
    legacy_windows = windows_tail.replace(
        "        vars.GAMENET_CI_RUNNER_MODE == 'self-hosted' &&\n", "", 1,
    )
    try:
        verify_runner_routing(before_windows + "  windows-msvc:\n" + legacy_windows)
    except AssertionError:
        pass
    else:
        raise AssertionError("legacy unconditional trusted-Windows routing was accepted")
    self_hosted_workflow_path = (
        repo_root / ".github" / "workflows" / "windows-self-hosted-ci.yml"
    )
    self_hosted_workflow = self_hosted_workflow_path.read_text(encoding="utf-8")
    ci_docs = (repo_root / "docs" / "development" / "ci.md").read_text(encoding="utf-8")

    require(self_hosted_workflow, "name: windows-self-hosted-ci")
    require(self_hosted_workflow, "on:\n  workflow_dispatch:")
    assert "pull_request:" not in self_hosted_workflow
    assert "\n  push:" not in self_hosted_workflow
    require(self_hosted_workflow, "permissions:\n  contents: read")
    self_hosted_job = job_block(self_hosted_workflow, "windows-iocp")
    require(
        self_hosted_job,
        "if: github.repository == 'YanqingXu/game-net-core' && "
        "github.ref == 'refs/heads/main'",
    )
    require(
        self_hosted_job,
        "runs-on: [self-hosted, windows, x64, gamenet-windows]",
    )
    require(self_hosted_job, "max-parallel: 1")
    require(self_hosted_job, "- Debug")
    require(self_hosted_job, "- Release")
    require(self_hosted_job, "GAMENET_BUILD_DIR: b")
    require(self_hosted_job, "GAMENET_CONSUMER_DIR: c")
    assert "build-windows-self-hosted-" not in self_hosted_job
    require(self_hosted_job, "- name: Bootstrap machine tool paths")
    require(self_hosted_job, "- name: Check repository guards")
    require(self_hosted_job, '"tests/ci/test_workflow_jobs.py"')
    require(self_hosted_job, "& py -3 $guard")
    require(self_hosted_job, '-G "Visual Studio 18 2026"')
    require(self_hosted_job, "--expected-total 141")
    require(self_hosted_job, "--timeout 30")
    require(self_hosted_job, "- name: Install and verify package consumer")
    require(self_hosted_job, "--expected-total 2")
    require(
        self_hosted_job,
        "--compatibility-baseline api/baselines/v0.3.1-ns5-reviewed.json",
    )
    require(self_hosted_job, "--fail-on-compatibility-decision")
    require(self_hosted_job, "--fail-on-stable-surface-review")
    require(
        self_hosted_job,
        "--compatibility-output ci-evidence/public-api-compatibility-diff.json",
    )
    evidence_summary = step_block(self_hosted_job, "Publish CI evidence summary")
    require(evidence_summary, 'Get-Content -LiteralPath $manifestPath -Raw')
    require(evidence_summary, "$env:GITHUB_STEP_SUMMARY")
    evidence_upload = step_block(self_hosted_job, "Upload CI evidence")
    require(evidence_upload, "continue-on-error: true")
    require(self_hosted_job, "uses: actions/upload-artifact@v4")
    require(self_hosted_job, "retention-days: 7")
    require(ci_docs, "Manual Windows Self-Hosted IOCP")
    require(ci_docs, "[self-hosted, windows, x64, gamenet-windows]")
    require(ci_docs, "does not run for `pull_request` or `push`")

    require(workflow, "linux-cmake:")
    require(workflow, "Linux CMake build and tests")
    require(workflow, "linux-asan-ubsan:")
    require(workflow, "Linux ASan/UBSan build and tests")
    require(workflow, "linux-tsan:")
    require(workflow, "Linux TSan race-oriented build and tests")
    require(workflow, "linux-release:")
    require(workflow, "Linux Release build")
    require(workflow, "windows-msvc:")
    require(workflow, "Windows MSVC IOCP build and tests")
    require(workflow, "windows-msvc-release:")
    require(workflow, "Windows MSVC IOCP Release build and tests")
    require(workflow, "ci-evidence-set:")
    require(workflow, "Aggregate six-job CI evidence")
    require(workflow, "GAMENET_CI_ARTIFACT_POLICY")
    require(workflow, "vars.GAMENET_CI_ARTIFACT_POLICY || 'required'")
    require(workflow, "vars.GAMENET_CI_RUNNER_MODE == 'self-hosted'")
    require(workflow, "github.event.pull_request.head.repo.full_name == github.repository")
    require(workflow, '\'["self-hosted","linux","x64","gamenet-endurance"]\'')
    require(workflow, '\'["ubuntu-24.04"]\'')
    require(workflow, '\'["self-hosted","windows","x64","gamenet-windows"]\'')
    require(workflow, '\'["windows-latest"]\'')
    assert workflow.count(
        '\'["self-hosted","linux","x64","gamenet-endurance"]\''
    ) == 5
    assert workflow.count('\'["ubuntu-24.04"]\'') == 5
    assert workflow.count(
        '\'["self-hosted","windows","x64","gamenet-windows"]\''
    ) == 2
    assert workflow.count('\'["windows-latest"]\'') == 2
    assert workflow.count("- name: Bootstrap self-hosted Windows tool paths") == 2
    require(workflow, "cancel-in-progress: true")
    require(workflow, "python3 tests/scope/test_intent_consistency.py")
    require(workflow, "python3 tests/scope/test_intent_metadata.py")
    require(workflow, "python tests/scope/test_intent_metadata.py")
    require(workflow, "python3 tests/scope/test_intent_semantics.py")
    require(workflow, "python tests/scope/test_intent_semantics.py")
    require(workflow, "python3 tests/api/test_public_api_manifest.py")
    require(workflow, "python tests/api/test_public_api_manifest.py")
    assert workflow.count("python3 tests/api/test_public_api_manifest.py") == 4
    assert workflow.count("python tests/api/test_public_api_manifest.py") == 2
    assert workflow.count("fetch-depth: 0") == 6, (
        "all six CI producers must fetch the tagged API baseline for provenance verification"
    )
    assert workflow.count("fetch-tags: true") == 6, (
        "all six CI producers must materialize annotated candidate tags"
    )
    assert workflow.count("- name: Restore annotated candidate tag object") == 6, (
        "all six CI producers must restore the annotated tag object after checkout"
    )
    assert workflow.count("if: github.ref_type == 'tag'") == 6
    assert workflow.count("git fetch --force --no-tags origin") == 6
    assert workflow.count(
        "+refs/tags/${{ github.ref_name }}:refs/tags/${{ github.ref_name }}"
    ) == 6
    require(workflow, "python3 tools/compare_public_api_manifest.py")
    assert workflow.count(
        "--compatibility-baseline api/baselines/v0.3.1-ns5-reviewed.json"
    ) == 2
    assert workflow.count("--fail-on-compatibility-decision") == 2
    assert workflow.count("--fail-on-stable-surface-review") == 2
    assert workflow.count(
        "--compatibility-output ci-evidence/public-api-compatibility-diff.json"
    ) == 2
    require(workflow, "--output ci-evidence/public-api-diff.json")
    assert workflow.count("python3 tools/compare_public_api_manifest.py") == 2
    assert workflow.count("ci-evidence/public-api-diff.json") == 2
    assert workflow.count("ci-evidence/public-api-compatibility-diff.json") == 2
    require(workflow, "python3 tests/ci/test_performance_regression.py")
    require(workflow, "python tests/ci/test_performance_regression.py")
    assert workflow.count("python3 tests/ci/test_performance_regression.py") == 4
    assert workflow.count("python tests/ci/test_performance_regression.py") == 2
    require(workflow, "python3 tests/ci/test_endurance_gate.py")
    require(workflow, "python tests/ci/test_endurance_gate.py")
    assert workflow.count("python3 tests/ci/test_endurance_gate.py") == 4
    assert workflow.count("python tests/ci/test_endurance_gate.py") == 2
    require(workflow, "python3 tests/cmake/test_install_package_contract.py")
    require(workflow, "python3 tests/cmake/test_packet_framer_fuzz_contract.py")
    require(workflow, "python3 tests/cmake/test_core_benchmark_contract.py")
    require(workflow, "python tests/cmake/test_core_benchmark_contract.py")
    require(workflow, "python3 tests/cmake/test_phase4_benchmark_contract.py")
    require(workflow, "python tests/cmake/test_phase4_benchmark_contract.py")
    require(workflow, "python3 tests/cmake/test_capacity_profile_contract.py")
    require(workflow, "python tests/cmake/test_capacity_profile_contract.py")
    require(workflow, "python tests/cmake/test_packet_framer_fuzz_contract.py")
    require(workflow, "python3 tests/cmake/test_logger_thread_contract.py")
    require(workflow, "python3 tests/cmake/test_event_loop_contracts.py")
    require(workflow, "python3 tests/cmake/test_event_loop_thread_pool_contracts.py")
    require(workflow, "python3 tests/cmake/test_migration_status_contract.py")
    require(workflow, "python3 tests/cmake/test_msvc_utf8_contract.py")
    require(workflow, "python3 tests/cmake/test_platform_backend_contract.py")
    require(workflow, "python3 tests/cmake/test_build_governance_contract.py")
    require(workflow, "python tests/cmake/test_build_governance_contract.py")
    assert workflow.count("python3 tests/cmake/test_build_governance_contract.py") == 4
    assert workflow.count("python tests/cmake/test_build_governance_contract.py") == 2
    require(workflow, "python3 tests/cmake/test_tcp_lifecycle_contracts.py")
    require(workflow, "python3 tests/cmake/test_tcp_connection_context_contract.py")
    require(workflow, "python3 tests/cmake/test_tcp_connection_thread_contract.py")
    require(workflow, "python3 tests/cmake/test_timer_queue_contracts.py")
    require(workflow, "python3 tests/cmake/test_threading_gate_contracts.py")
    require(workflow, "python3 tests/cmake/test_windows_iocp_milestone_contract.py")
    require(workflow, "python3 tests/cmake/test_windows_iocp_data_path_contract.py")
    require(workflow, "python3 tests/cmake/test_runtime_profile_contract.py")
    require(workflow, "python tests/cmake/test_runtime_profile_contract.py")
    require(workflow, "python3 tests/cmake/test_multi_io_queued_profile_contract.py")
    require(workflow, "python tests/cmake/test_multi_io_queued_profile_contract.py")
    require(workflow, "python3 tests/cmake/test_dedicated_fixed_tick_profile_contract.py")
    require(workflow, "python tests/cmake/test_dedicated_fixed_tick_profile_contract.py")
    require(workflow, "python3 tests/cmake/test_sharded_hybrid_profile_contract.py")
    require(workflow, "python tests/cmake/test_sharded_hybrid_profile_contract.py")
    require(workflow, "python3 tests/cmake/test_io_uring_completion_engine_contract.py")
    require(workflow, "python tests/cmake/test_io_uring_completion_engine_contract.py")
    assert workflow.count(
        "python3 tests/cmake/test_io_uring_completion_engine_contract.py"
    ) == 4
    assert workflow.count(
        "python tests/cmake/test_io_uring_completion_engine_contract.py"
    ) == 2
    require(workflow, "python3 tests/cmake/test_release_safe_tests.py")
    require(workflow, "python3 tests/ci/test_long_soak_workflow.py")
    require(workflow, "python3 tests/ci/test_core_benchmark_workflow.py")
    require(workflow, "python tests/ci/test_core_benchmark_workflow.py")
    require(workflow, "python3 tests/ci/test_phase4_benchmark_workflow.py")
    require(workflow, "python tests/ci/test_phase4_benchmark_workflow.py")
    require(workflow, "Configure PacketFramer libFuzzer smoke")
    require(workflow, "-DGAMENET_BUILD_FUZZING=ON")
    require(workflow, "--target gamenet_fuzz_packet_framer")
    require(workflow, "tests/fuzz/corpus/packet_framer")
    require(workflow, "-runs=1000")
    require(workflow, "-DCMAKE_BUILD_TYPE=Release")
    require(workflow, "-DGAMENET_BUILD_TESTING=ON")
    require(workflow, "-DGAMENET_ENABLE_TSAN=ON")
    require(workflow, "-DGAMENET_ENABLE_TLS=OFF")
    require(workflow, "-DGAMENET_ENABLE_EXPERIMENTAL=OFF")
    linux_io_uring = step_block(
        job_block(workflow, "linux-cmake"),
        "Build and test experimental IOE-X1–X15 io_uring",
    )
    require(linux_io_uring, "-DGAMENET_ENABLE_EXPERIMENTAL=ON")
    require(linux_io_uring, "--expected-total 152")
    require(linux_io_uring, "--expect-label experimental=12")
    require(linux_io_uring, "--target gamenet_io_uring_contracts")
    require(
        linux_io_uring,
        "test_io_uring_",
    )
    require(linux_io_uring, "event_loop_pump")
    require(linux_io_uring, "tcp_connection_driver")
    require(linux_io_uring, "zero_progress_probe")
    require(linux_io_uring, "tcp_connection_hub")
    require(linux_io_uring, "tcp_connection_hub_capacity")
    require(linux_io_uring, "tcp_connection_adapter")
    require(linux_io_uring, "tcp_multi_owner_server")
    require(linux_io_uring, "tcp_client")
    require(linux_io_uring, "test_cross_backend_tcp_semantics")
    linux_io_uring_consumer = step_block(
        job_block(workflow, "linux-cmake"),
        "Install and verify experimental io_uring package consumer",
    )
    require(linux_io_uring_consumer, "build-default-experimental-component-probe")
    require(linux_io_uring_consumer, "default package unexpectedly exposed")
    build_package = f"{LINUX_BUILD} build-io-uring-experimental"
    require(linux_io_uring_consumer, build_package)
    for target in (
        "gamenet_core", "gamenet_protocol", "gamenet_rpc", "gamenet_transport", "gamenet_game_session",
        "gamenet_game_logic", "gamenet_broadcast", "gamenet_experimental_io_uring",
    ):
        require(linux_io_uring_consumer, target)
    assert linux_io_uring_consumer.index(build_package) < linux_io_uring_consumer.index(
        "cmake --install build-io-uring-experimental"
    ), "all installed libraries must be built before installing the experimental package"
    require(linux_io_uring_consumer, "cmake --install build-io-uring-experimental")
    require(
        linux_io_uring_consumer,
        "tests/cmake/experimental_io_uring_install_consumer",
    )
    require(linux_io_uring_consumer, "--expected-total 1")
    require(
        linux_io_uring_consumer,
        "experimental-io-uring-install-consumer-inventory.json",
    )
    require(
        linux_io_uring_consumer,
        "experimental-io-uring-install-consumer-junit.xml",
    )
    require(
        linux_io_uring_consumer,
        "experimental-io-uring-install-consumer-ctest.log",
    )
    linux_io_uring_asan = step_block(
        job_block(workflow, "linux-asan-ubsan"),
        "Build and test experimental IOE-X1–X15 io_uring with ASan/UBSan",
    )
    require(linux_io_uring_asan, "-DGAMENET_ENABLE_ASAN_UBSAN=ON")
    require(linux_io_uring_asan, "-DGAMENET_ENABLE_EXPERIMENTAL=ON")
    require(linux_io_uring_asan, "detect_leaks=1:halt_on_error=1")
    require(linux_io_uring_asan, "--expected-total 152")
    require(linux_io_uring_asan, "--expect-label experimental=12")
    require(linux_io_uring_asan, "zero_progress_probe")
    require(linux_io_uring_asan, "tcp_connection_hub")
    require(linux_io_uring_asan, "tcp_connection_hub_capacity")
    require(linux_io_uring_asan, "tcp_connection_adapter")
    require(linux_io_uring_asan, "tcp_multi_owner_server")
    require(linux_io_uring_asan, "tcp_client")
    require(linux_io_uring_asan, "test_cross_backend_tcp_semantics")
    require(linux_io_uring_asan, "--target gamenet_io_uring_contracts")
    assert "\n      -R '^contract.io_engine.test_io_uring_" not in workflow, (
        "io_uring CTest regex must remain inside its YAML run block"
    )
    require(workflow, "cmake --install build --prefix \"$PWD/build/_install\"")
    require(workflow, "cmake -S tests/cmake/install_consumer")
    require(workflow, "-DCMAKE_PREFIX_PATH=\"$PWD/build/_install\"")
    require(workflow, "ctest --test-dir build-release --output-on-failure")
    require(workflow, "ctest --test-dir build-tsan --output-on-failure -L threading --timeout 60")
    require(workflow, "-G \"Visual Studio 18 2026\"")
    require(workflow, "-A x64")
    require(workflow, "cmake --build build-windows --config Debug --parallel")
    require(workflow, "ctest --test-dir build-windows -C Debug --output-on-failure --timeout 30")
    require(workflow, "python tests/ci/test_long_soak_workflow.py")
    require(workflow, "cmake --install build-windows --config Debug --prefix \"$pwd/build-windows/_install\"")
    require(workflow, "cmake -S tests/cmake/install_consumer -B build-windows-install-consumer")
    require(workflow, "-DCMAKE_PREFIX_PATH=\"$pwd/build-windows/_install\"")
    require(workflow, "cmake --build build-windows-install-consumer --config Debug --parallel")
    require(workflow, "ctest --test-dir build-install-consumer --output-on-failure")
    require(
        workflow,
        "ctest --test-dir build-windows-install-consumer -C Debug --output-on-failure",
    )

    for job_name, interpreter in PROVENANCE_JOBS:
        job = job_block(workflow, job_name)
        tag_restore = step_block(job, "Restore annotated candidate tag object")
        require(tag_restore, "if: github.ref_type == 'tag'")
        require(tag_restore, "git fetch --force --no-tags origin")
        require(
            tag_restore,
            "+refs/tags/${{ github.ref_name }}:refs/tags/${{ github.ref_name }}",
        )
        source_checkout = step_block(job, "Checkout migration provenance source")
        require(source_checkout, "uses: actions/checkout@v4")
        require(source_checkout, f"repository: {SOURCE_REPOSITORY}")
        require(source_checkout, f"ref: {SOURCE_COMMIT}")
        require(source_checkout, "path: mini_trantor")
        require(source_checkout, "persist-credentials: false")

        guards = step_block(job, "Check repository guards")
        verifier = f"{interpreter} tools/verify_migration_provenance.py"
        semantic_guard = f"{interpreter} tests/scope/test_intent_semantics.py"
        require(guards, verifier)
        require(guards, semantic_guard)
        require(guards, f"{interpreter} tests/cmake/test_build_governance_contract.py")
        require(
            guards,
            f"{interpreter} tests/cmake/test_io_uring_completion_engine_contract.py",
        )
        assert guards.index(verifier) < guards.index(semantic_guard), (
            f"{job_name} must verify immutable migration provenance before intent semantics"
        )
        assert job.index(source_checkout) < job.index(guards), (
            f"{job_name} must checkout migration provenance before repository guards"
        )
        assert job.index(tag_restore) < job.index(source_checkout), (
            f"{job_name} must restore the annotated candidate tag before provenance"
        )

    assert workflow.count("- name: Checkout migration provenance source") == len(PROVENANCE_JOBS)
    assert workflow.count(f"repository: {SOURCE_REPOSITORY}") == len(PROVENANCE_JOBS)
    assert workflow.count(f"ref: {SOURCE_COMMIT}") == len(PROVENANCE_JOBS)

    for job_name, contract in JOB_CONTRACTS.items():
        verify_job_evidence_contract(job_name, job_block(workflow, job_name), contract)

    aggregate_job = job_block(workflow, "ci-evidence-set")
    require(aggregate_job, "if: always()")
    require(aggregate_job, "timeout-minutes: 10")
    for job_name in JOB_CONTRACTS:
        require(aggregate_job, f"- {job_name}")
    producer_results = step_block(aggregate_job, "Verify six producer job results")
    for job_name in JOB_CONTRACTS:
        require(producer_results, f"needs['{job_name}'].result")
    require(producer_results, "all six producer jobs must succeed")
    download = step_block(aggregate_job, "Download six producer evidence artifacts")
    require(download, "id: producer-evidence-download")
    require(
        download,
        "continue-on-error: ${{ env.GAMENET_CI_ARTIFACT_POLICY == 'best-effort' }}",
    )
    require(download, "uses: actions/download-artifact@v4")
    require(download, "pattern: ci-evidence-*-${{ github.sha }}-${{ github.run_id }}-${{ github.run_attempt }}")
    require(download, "path: ci-evidence-producers")
    require(download, "merge-multiple: false")
    availability = step_block(aggregate_job, "Check producer evidence availability")
    require(availability, "id: producer-evidence-availability")
    require(availability, "if: always()")
    require(
        availability,
        "GAMENET_CI_ARTIFACT_DOWNLOAD_OUTCOME: "
        "${{ steps.producer-evidence-download.outcome }}",
    )
    require(availability, "producer_count")
    require(availability, "available=true")
    require(availability, "available=false")
    require(availability, "best-effort")
    require(availability, "Producer job results remain authoritative")
    aggregate = step_block(aggregate_job, "Verify and aggregate six-job evidence")
    require(aggregate, "id: aggregate-evidence-verification")
    require(
        aggregate,
        "if: steps.producer-evidence-availability.outputs.available == 'true'",
    )
    require(aggregate, "python3 tools/verify_ci_evidence_set.py")
    require(aggregate, "--require-gateway")
    require(aggregate, "--input-root ci-evidence-producers")
    require(aggregate, "--output ci-evidence-aggregate/manifest.json")
    aggregate_upload = step_block(aggregate_job, "Upload aggregate CI evidence")
    require(aggregate_upload, "id: aggregate-evidence-upload")
    require(aggregate_upload, "always() &&")
    require(aggregate_upload, "steps.aggregate-evidence-verification.outcome == 'success'")
    require(
        aggregate_upload,
        "continue-on-error: ${{ env.GAMENET_CI_ARTIFACT_POLICY == 'best-effort' }}",
    )
    require(aggregate_upload, "uses: actions/upload-artifact@v4")
    require(aggregate_upload, f"name: {AGGREGATE_ARTIFACT_NAME}")
    require(aggregate_upload, "path: ci-evidence-aggregate/")
    require(aggregate_upload, "if-no-files-found: error")
    require(aggregate_upload, "retention-days: 7")
    aggregate_report = step_block(aggregate_job, "Report aggregate CI evidence")
    require(aggregate_report, "if: always()")
    require(
        aggregate_report,
        "GAMENET_CI_ARTIFACT_AVAILABLE: "
        "${{ steps.producer-evidence-availability.outputs.available }}",
    )
    require(aggregate_report, "No retained aggregate artifact may be claimed")
    assert (
        aggregate_job.index(producer_results)
        < aggregate_job.index(download)
        < aggregate_job.index(availability)
        < aggregate_job.index(aggregate)
        < aggregate_job.index(aggregate_upload)
        < aggregate_job.index(aggregate_report)
    )

    assert workflow.count("- name: Record toolchain evidence") == len(JOB_CONTRACTS)
    assert workflow.count("- name: Verify CTest inventory") == len(JOB_CONTRACTS)
    assert workflow.count("- name: Write CI evidence manifest") == len(JOB_CONTRACTS)
    assert workflow.count("- name: Upload CI evidence") == len(JOB_CONTRACTS)
    assert workflow.count("- name: Report CI evidence upload") == len(JOB_CONTRACTS)
    preflight_count = sum(contract.interpreter == "python3" for contract in JOB_CONTRACTS.values())
    upload_count = len(JOB_CONTRACTS) + preflight_count + 1
    assert workflow.count("- name: Retain Linux build preflight") == preflight_count
    assert workflow.count(f"name: {LINUX_PREFLIGHT_NAME}") == preflight_count
    assert workflow.count("uses: actions/upload-artifact@v4") == upload_count
    assert workflow.count("uses: actions/download-artifact@v4") == 1
    assert workflow.count(
        "continue-on-error: ${{ env.GAMENET_CI_ARTIFACT_POLICY == 'best-effort' }}"
    ) == upload_count + 1
    assert workflow.count("--artifact-name") == len(JOB_CONTRACTS)
    assert workflow.count("--require-canonical-artifact-name") == len(JOB_CONTRACTS)
    for line in workflow.splitlines():
        if "--command '" in line and "experimental_io_uring" in line:
            assert line.rstrip().endswith("\\"), (
                "all non-final experimental evidence commands must continue the "
                "write_ci_evidence invocation"
            )
    assert workflow.count(f"name: {ARTIFACT_NAME}") == len(JOB_CONTRACTS)
    assert workflow.count("retention-days: 7") == upload_count
    assert workflow.count(f"--expected-total {EXPECTED_CTEST_TOTAL}") == 2 * len(JOB_CONTRACTS)
    assert len(re.findall(r"--expected-total 2(?=\s|['\"])", workflow)) == 6
    assert workflow.count(f"--expect-label threading={EXPECTED_THREADING_TOTAL}") == 2
    assert workflow.count("path: ci-evidence/") == len(JOB_CONTRACTS)
    assert workflow.count("if-no-files-found: error") == upload_count
    verify_manifest_writer(repo_root)
    verify_evidence_set_verifier(repo_root)

    require(ci_docs, "tools/verify_migration_provenance.py")
    require(ci_docs, SOURCE_REPOSITORY)
    require(ci_docs, SOURCE_COMMIT)
    require(ci_docs, "Git object")
    require(ci_docs, "tools/verify_ctest_inventory.py")
    require(ci_docs, "tools/write_ci_evidence.py")
    require(ci_docs, "tools/verify_ci_evidence_set.py")
    require(ci_docs, "gamenet.ci_evidence.v1")
    require(ci_docs, "gamenet.ci_evidence_set.v1")
    require(ci_docs, "exactly 141")
    require(ci_docs, "threading=113")
    require(ci_docs, "exactly 2")
    require(ci_docs, "--output-junit")
    require(ci_docs, "--output-log")
    require(ci_docs, "7 days")
    require(ci_docs, "artifact_name")
    require(ci_docs, "job_before_evidence_upload")
    require(ci_docs, "CTest 3.21 or newer")
    require(ci_docs, "GitHub Actions job metadata")
    require(ci_docs, "checkout_sha")
    require(ci_docs, "pre_upload_status")
    require(ci_docs, "runner")
    require(ci_docs, "GAMENET_CI_RUNNER_MODE")
    require(ci_docs, "GAMENET_CI_ARTIFACT_POLICY")
    require(ci_docs, "best-effort")
    require(ci_docs, "same-repository")
    require(ci_docs, "no aggregate evidence")

    linux_debug = job_block(workflow, "linux-cmake")
    linux_asan_ubsan = job_block(workflow, "linux-asan-ubsan")
    windows_debug = job_block(workflow, "windows-msvc")
    windows_release = job_block(workflow, "windows-msvc-release")

    require(linux_debug, f"{LINUX_BUILD} build-install-consumer")
    require(linux_debug, "ctest --test-dir build-install-consumer --output-on-failure")
    asan_runner = step_block(
        linux_asan_ubsan,
        "Verify self-hosted ASan/UBSan runner environment",
    )
    require(asan_runner, "TracerPid")
    require(asan_runner, "kernel.yama.ptrace_scope=0")
    require(asan_runner, "ci-evidence/asan-ubsan-runner.txt")
    require(windows_debug, "cmake --build build-windows-install-consumer --config Debug --parallel")
    require(
        windows_debug,
        "ctest --test-dir build-windows-install-consumer -C Debug --output-on-failure",
    )
    require(windows_release, "cmake -S . -B build-windows-release")
    require(windows_release, "cmake --build build-windows-release --config Release --parallel")
    require(
        windows_release,
        "ctest --test-dir build-windows-release -C Release --output-on-failure --timeout 30",
    )
    require(
        windows_release,
        'cmake --install build-windows-release --config Release --prefix "$pwd/build-windows-release/_install"',
    )
    require(
        windows_release,
        "cmake -S tests/cmake/install_consumer -B build-windows-release-install-consumer",
    )
    require(
        windows_release,
        'DCMAKE_PREFIX_PATH="$pwd/build-windows-release/_install"',
    )
    require(
        windows_release,
        "cmake --build build-windows-release-install-consumer --config Release --parallel",
    )
    require(
        windows_release,
        "ctest --test-dir build-windows-release-install-consumer -C Release --output-on-failure",
    )


if __name__ == "__main__":
    main()
