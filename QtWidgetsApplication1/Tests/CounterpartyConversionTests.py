"""Offline CLI integration tests; sources are never modified or uploaded."""
import argparse
import copy
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile
import zipfile


def account(code, name, year=2026, types=("W", "", "", "", "", "")):
    return dict(AcctCode=code, AcctName=name, AccountYear=year,
                AcctProjCount=sum(bool(t) for t in types), AllowNullAATypes="W,D",
                **{f"AcctProjTypeCode{i}": t for i, t in enumerate(types, 1)})


def item(code, name, kind="W", parent=""):
    return dict(ProjCode=code, ProjName=name, ProjTypeCode=kind,
                ProjParentCode=parent, ProjLevel=1, ProjIsDetail=1)


def row(code, project="a", year=2026):
    return dict(AcctCode=code, IntYear=year, ProjCode1=project,
                DebitBal=12.34, CreditBal=0, Summary='quoted "name" {x}')


def fixture():
    return dict(GLProjectTypeList=[dict(ProjTypeCode="W", ProjTypeName="往来单位"),
                                   dict(ProjTypeCode="D", ProjTypeName="部门")],
                GLProjectList=[item("a", "甲公司"), item("b", "乙公司"), item("d", "部门", "D")],
                GLAccountList=[account("1", "应收账款"), account("2", "预付账款"),
                               account("3", "其他应付款"), account("4", "其他往来")],
                GLVoucherList=[row(str(i)) for i in range(1, 5)],
                GLBalanceList=[dict(row(str(i)), BegBal=123.45) for i in range(1, 5)],
                GLBalanceFullList=[], Metadata={"Keep": "unchanged"})


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("cli", type=Path)
    parser.add_argument("--sample", type=Path)
    args = parser.parse_args()
    cli = args.cli.resolve()
    count = 0
    with tempfile.TemporaryDirectory(prefix="counterparty-tests-") as tmp:
        work = Path(tmp)

        def invoke(path, out, ok=True):
            nonlocal count
            before = digest(path)
            proc = subprocess.run([str(cli), "packages", "convert-counterparties", "--input", str(path),
                                   "--output-dir", str(out)], capture_output=True, timeout=150)
            response = json.loads(proc.stdout.decode("utf-8-sig"))
            assert response["ok"] == ok, response
            assert (proc.returncode == 0) == ok, response
            assert before == digest(path), "source changed"
            count += 1
            return response.get("data", response.get("error"))

        def convert(data, ok=True, raw=None):
            source = work / f"case-{count}.json"
            source.write_bytes(raw if raw is not None else json.dumps(data, ensure_ascii=False).encode())
            out = work / f"out-{count}"
            result = invoke(source, out, ok)
            if not ok:
                assert not out.exists() or not list(out.iterdir()), "failed operation published output"
                return result
            if not result["changed"]:
                assert not result["output"]
                return None, result
            return json.loads(Path(result["output"]).read_bytes()), result

        data = fixture()
        converted, stats = convert(data)
        kinds = {x["ProjTypeName"]: x["ProjTypeCode"] for x in converted["GLProjectTypeList"]}
        assert set(kinds) == {"客户", "供应商", "部门"}
        assert stats["sourceItems"] == 2 and stats["createdItems"] == 4
        assert stats["customerAccounts"] == stats["supplierAccounts"] == 2
        assert [x["AcctProjTypeCode1"] for x in converted["GLAccountList"]] == ["003", "004", "004", "003"]
        assert converted["GLVoucherList"] == data["GLVoucherList"]
        assert converted["GLBalanceList"] == data["GLBalanceList"]
        assert all("W" not in a["AllowNullAATypes"].split(',') for a in converted["GLAccountList"])
        unchanged, stats = convert(converted)
        assert unchanged is None and not stats["changed"], "conversion must be idempotent"

        # Existing target categories merge same names when their codes agree.
        data = fixture()
        data["GLProjectTypeList"] += [dict(ProjTypeCode="C", ProjTypeName="客户"),
                                      dict(ProjTypeCode="S", ProjTypeName="供应商")]
        data["GLProjectList"] += [item("a", "甲公司", "C"), item("a", "甲公司", "S")]
        converted, stats = convert(data)
        assert stats["mergedItems"] == 2 and stats["createdItems"] == 2
        assert converted["GLVoucherList"] == data["GLVoucherList"]
        assert converted["GLBalanceList"] == data["GLBalanceList"]
        assert len(converted["GLProjectList"]) == 5

        # Same-name/different-code and same-code/different-name merges update
        # both opening balances and voucher references without changing other fields.
        data["GLProjectList"][-1]["ProjCode"] = "existing"
        converted, stats = convert(data)
        assert stats["changedReferenceLists"] == {"GLBalanceList": 2, "GLVoucherList": 2}
        assert stats["changedReferenceRows"] == 4
        for key in ("GLVoucherList", "GLBalanceList"):
            for old, new in zip(data[key], converted[key]):
                expected = dict(old)
                if old["AcctCode"] in ("2", "3"): expected["ProjCode1"] = "existing"
                assert new == expected
        data["GLProjectList"][-1] = item("a", "另一个单位", "S")
        converted, _ = convert(data)
        supplier_code = next(x["ProjCode"] for x in converted["GLProjectList"]
                             if x["ProjTypeCode"] == "S" and x["ProjName"] == "甲公司")
        assert supplier_code != "a"
        assert converted["GLVoucherList"][1]["ProjCode1"] == supplier_code
        assert converted["GLBalanceList"][1]["ProjCode1"] == supplier_code

        # Existing target slots: merge matching units and move missing values;
        # genuinely different units on the same row remain an error.
        data = fixture()
        data["GLProjectTypeList"].append(dict(ProjTypeCode="C", ProjTypeName="客户"))
        data["GLProjectList"].append(item("a", "甲公司", "C"))
        data["GLAccountList"][0] = account("1", "应收账款", types=("W", "C", "D", "", "", ""))
        data["GLVoucherList"][0].update(ProjCode2="a", ProjCode3="d")
        converted, stats = convert(data)
        assert stats["changedReferenceRows"] == 2
        assert converted["GLAccountList"][0]["AcctProjCount"] == 2
        for key in ("GLVoucherList", "GLBalanceList"):
            expected = dict(data[key][0], ProjCode1="", ProjCode2="a")
            assert converted[key][0] == expected
        data["GLProjectList"].append(item("different", "另一个客户", "C"))
        data["GLVoucherList"][0]["ProjCode2"] = "different"
        convert(data, False)

        # Existing target aliases must also be remapped, even on accounts which
        # never used the source category. Any list using the slot schema participates.
        data = fixture()
        data["GLProjectTypeList"].append(dict(ProjTypeCode="C", ProjTypeName="客户"))
        data["GLProjectList"] += [item("old", "甲公司", "C"), item("alias", "甲公司", "C")]
        data["GLAccountList"].append(account("5", "已有客户", types=("C", "", "", "", "", "")))
        data["GLVoucherList"].append(row("5", "alias"))
        data["GLJournalList"] = [row("5", "alias")]
        data["GLInvoiceList"] = [row("1")]
        data["GLBalanceFullList"] = [row("1")]
        data["GLBalanceFullList"][0]["Code"] = data["GLBalanceFullList"][0].pop("AcctCode")
        converted, stats = convert(data)
        for key in ("GLJournalList", "GLInvoiceList", "GLBalanceFullList"):
            assert converted[key][0]["ProjCode1"] == "old"
            assert stats["changedReferenceLists"][key] == 1
        assert converted["GLVoucherList"][-1]["ProjCode1"] == "old"
        assert stats["changedReferenceRows"] == 8
        for key in ("GLVoucherList", "GLBalanceList", "GLJournalList", "GLInvoiceList", "GLBalanceFullList"):
            assert len(data[key]) == len(converted[key])
            for old, new in zip(data[key], converted[key]):
                assert {k: v for k, v in old.items() if not k.startswith("ProjCode")} == {k: v for k, v in new.items() if not k.startswith("ProjCode")}

        # Same account code in different years must use each year's name/configuration.
        data = fixture()
        data["GLAccountList"].append(account("1", "应付账款", 2025))
        data["GLVoucherList"].append(row("1", year=2025))
        converted, _ = convert(data)
        assert converted["GLAccountList"][-1]["AcctProjTypeCode1"] == "004"
        assert converted["GLAccountList"][0]["AcctProjTypeCode1"] == "003"
        data["GLVoucherList"][-1].pop("IntYear")
        convert(data, False)

        # Hierarchy, code collisions, source duplicates and indirect record lists.
        data = fixture()
        data["GLProjectList"] += [item("parent", "父单位"), item("child", "子单位", parent="parent"),
                                  item("alias", "甲公司")]
        data["GLJournalList"] = [row("1", "alias")]
        data["GLProjectTypeList"].append(dict(ProjTypeCode="003", ProjTypeName="其他类别"))
        converted, _ = convert(data)
        kinds = {x["ProjTypeName"]: x["ProjTypeCode"] for x in converted["GLProjectTypeList"]}
        assert kinds["客户"] != "003"
        for kind in (kinds["客户"], kinds["供应商"]):
            items = {x["ProjCode"]: x for x in converted["GLProjectList"] if x["ProjTypeCode"] == kind}
            assert items["child"]["ProjParentCode"] == "parent" and items["child"]["ProjLevel"] == 2
            assert items["parent"]["ProjIsDetail"] == 0
            assert "alias" not in items
        assert converted["GLJournalList"][0]["ProjCode1"] == "a"
        data["GLProjectList"][-2]["ProjParentCode"] = "missing"
        convert(data, False)

        data = fixture()
        data["GLVoucherList"][0]["ProjCode1"] = "not-found"
        convert(data, False)
        data = fixture()
        data["GLAccountList"].append(copy.deepcopy(data["GLAccountList"][0]))
        convert(data, False)
        data = fixture()
        data["GLProjectTypeList"] += [dict(ProjTypeCode="C1", ProjTypeName="客户"), dict(ProjTypeCode="C2", ProjTypeName="客户")]
        convert(data, False)
        convert(None, False, b'{"GLProjectTypeList":[],"GLProjectTypeList":[]}')

        # Amounts and large IDs retain their exact bytes. The entire voucher and
        # balance arrays, including whitespace, are copied unchanged.
        data = fixture()
        data["Metadata"]["id"] = 9223372036854775807
        raw = json.dumps(data, ensure_ascii=False, indent=2).encode().replace(b'12.34', b'123456789012345.123456789')
        converted, result = convert(data, raw=b'\xef\xbb\xbf' + raw)
        output = Path(result["output"]).read_bytes()
        assert output.count(b'123456789012345.123456789') == raw.count(b'123456789012345.123456789')
        assert b'9223372036854775807' in output and output.startswith(b'\xef\xbb\xbf')
        for key, following in [(b'"GLVoucherList"', b'"GLBalanceList"'), (b'"GLBalanceList"', b'"GLBalanceFullList"')]:
            assert raw[raw.index(key):raw.index(following)] == output[output.index(key):output.index(following)]

        # Changed reference rows still preserve exact financial text and large IDs.
        data["GLProjectTypeList"].append(dict(ProjTypeCode="C", ProjTypeName="客户"))
        data["GLProjectList"].append(item("existing", "甲公司", "C"))
        raw = json.dumps(data, ensure_ascii=False).encode().replace(b'12.34', b'123456789012345.123456789')
        converted, result = convert(data, raw=raw)
        output = Path(result["output"]).read_bytes()
        assert output.count(b'123456789012345.123456789') == raw.count(b'123456789012345.123456789')
        assert b'9223372036854775807' in output
        assert converted["GLVoucherList"][0]["ProjCode1"] == "existing"
        assert converted["GLBalanceList"][0]["ProjCode1"] == "existing"

        # ZIP round-trip, attachment contents/path, source hash, output collisions.
        source = work / "nested.zip"
        payload = b'attachment\x00\xff'
        with zipfile.ZipFile(source, "w") as archive:
            archive.writestr("folder/AccountSet.json", json.dumps(fixture(), ensure_ascii=False))
            archive.writestr("FinancialTables.json", payload)
        result = invoke(source, work / "zip-output")
        first = Path(result["output"])
        with zipfile.ZipFile(first) as archive:
            assert archive.read("FinancialTables.json") == payload
            assert set(archive.namelist()) == {"folder/AccountSet.json", "FinancialTables.json"}
        first_hash = digest(first)
        second = invoke(source, work / "zip-output")
        assert second["output"] != str(first) and digest(first) == first_hash
        duplicate = work / "duplicate.zip"
        with zipfile.ZipFile(duplicate, "w") as archive:
            archive.writestr("AccountSet.json", '{}')
            archive.writestr("nested/AccountSet.json", '{}')
        invoke(duplicate, work / "invalid-zip", False)

        if args.sample:
            result = invoke(args.sample, work / "sample")
            with zipfile.ZipFile(args.sample) as original, zipfile.ZipFile(result["output"]) as output:
                assert set(original.namelist()) == set(output.namelist())
                key = next(n for n in original.namelist() if n.endswith("AccountSet.json"))
                before = json.loads(original.read(key))
                after = json.loads(output.read(key))
                for n in original.namelist():
                    if n != key: assert original.read(n) == output.read(n)
                old_type = {x["ProjTypeCode"] for x in before["GLProjectTypeList"] if x["ProjTypeName"] == "往来单位"}
                new_types = {x["ProjTypeName"]: x["ProjTypeCode"] for x in after["GLProjectTypeList"]}
                source_items = [x for x in before["GLProjectList"] if x["ProjTypeCode"] in old_type]
                assert len(source_items) == 258
                for name in ("客户", "供应商"):
                    new_items = [x for x in after["GLProjectList"] if x["ProjTypeCode"] == new_types[name]]
                    assert len(new_items) == 258
                    assert {x["ProjName"] for x in new_items} == {x["ProjName"] for x in source_items}
                assert not any(x["ProjTypeCode"] in old_type for x in after["GLProjectList"])
                for old, new in zip(before["GLAccountList"], after["GLAccountList"]):
                    expected = copy.deepcopy(old)
                    dest = new_types["供应商" if any(t in old["AcctName"] for t in ("预付", "应付")) else "客户"]
                    for slot in range(1, 7):
                        field = f"AcctProjTypeCode{slot}"
                        if old.get(field) in old_type: expected[field] = dest
                    assert new == expected, (old["AcctCode"], new, expected)
                for key in before:
                    if key not in ("GLAccountList", "GLProjectList", "GLProjectTypeList"):
                        assert before[key] == after[key], key
                print("SAMPLE PASS:", json.dumps(result, ensure_ascii=False))
    print(f"PASS: {count} conversion cases; source hashes, exact amounts, attachments and failure atomicity verified.")


if __name__ == "__main__":
    main()
