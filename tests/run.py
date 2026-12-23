"""Offline ARM regression, deployment failure injection and package checks."""
import ast
import contextlib
import io
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0,str(ROOT))
from tools import deploy_psv as deploy
from tools.toolchain import VITASDK, ENV


class FakeFTP:
    def __init__(self, fail=None):
        self.files = {"/ux0:/VPK/x":b"original", "/ur0:/tai/config.txt":b"*main\n"}
        self.fail = fail

    def retrlines(self,cmd,callback):
        for name,data in self.files.items():
            if name.startswith(cmd[5:]):
                callback("-rw-r--r-- 1 vita vita %d Dec 23 01:00 %s" % (len(data),name.rsplit("/",1)[1]))

    def retrbinary(self,cmd,callback,**kw):
        callback(self.files[cmd[5:]])

    def storbinary(self,cmd,fp,**kw):
        self.files[cmd[5:]] = b"truncated" if self.fail=="stage" else fp.read()

    def rename(self,src,dst):
        self.files[dst]=self.files.pop(src)
        if self.fail=="rename" and dst=="/ur0:/tai/config.txt":
            self.fail=None
            raise ConnectionError("dropped after RNTO")

    def voidcmd(self,cmd):
        del self.files[cmd[5:]]
    def close(self):
        pass


class Regression(unittest.TestCase):
    def test_arm(self):
        out=ROOT/"build/tests"
        out.mkdir(parents=True,exist_ok=True)
        env=dict(ENV,TMP=str(out),TEMP=str(out))
        elf=out/"save.elf"
        subprocess.run([VITASDK/"bin/arm-vita-eabi-gcc.exe","-mcpu=arm7tdmi",
                        "-mfloat-abi=soft","-marm","-Os","-fno-builtin","-nostdlib",
                        "-Wl,-Ttext=0x8000","-Wl,-e,_start",ROOT/"tests/test_arm.c","-o",elf],
                       env=env,check=True)
        r=subprocess.run([VITASDK/"bin/arm-vita-eabi-run.exe",elf],env=env,timeout=45)
        self.assertEqual(r.returncode,0,"see CHECK line in tests/test_save.c or check_chunk")

    def test_ftp_transaction(self):
        for fail in [None,"stage","rename"]:
            with self.subTest(fail=fail), tempfile.TemporaryDirectory(dir=ROOT/"build") as tmp:
                f=FakeFTP(fail)
                old=f.files.copy()
                new={"/ux0:/VPK/x":b"new","/ux0:/VPK/y":b"new UI","/ur0:/tai/config.txt":b"changed"}
                with patch.object(deploy,"ROOT",Path(tmp)),contextlib.redirect_stdout(io.StringIO()):
                    if fail:
                        with self.assertRaises((ConnectionError,RuntimeError)):
                            deploy.deploy_verified(f,new,lambda:f)
                    else:
                        deploy.deploy_verified(f,new)
                        deploy.deploy_verified(f,new)
                for name in new:
                    self.assertEqual(f.files.get(name),(old if fail else new).get(name))
                self.assertFalse(any(k.endswith((".part",".bak")) for k in f.files))

    def test_plugin(self):
        p="ur0:tai/vitacloud_shell.suprx"
        for txt in ("*main\n#"+p, "*KERNEL\n"+p+"\n*main # x\n", ""):
            fixed,changed=deploy.ensure_plugin_in_config(txt,p)
            self.assertTrue(changed)
            self.assertEqual(deploy.ensure_plugin_in_config(fixed,p),(fixed,False))

    def test_sources(self):
        for folder in ("tools","tests","."):
            for f in (ROOT/folder).glob("**/*.py" if folder!="." else "*.py"):
                ast.parse(f.read_text(encoding="utf8"),filename=str(f))

    def test_release(self):
        files=deploy.release_files()
        self.assertEqual(len(files),3)
        if (ROOT/"backups/2.1").is_dir():
            previous=deploy.release_files(True)
            self.assertIn("/ux0:/data/VitaCloudSave/vitacloud_ui_21.suprx",previous)
        self.assertIn("/ux0:/data/VitaCloudSave/vitacloud_ui_216.suprx",files)
        if (ROOT/"backups/2.1.5").is_dir():
            self.assertIn("/ux0:/data/VitaCloudSave/vitacloud_ui_215.suprx",deploy.release_files(restore_215=True))
        if (ROOT/"backups/2.1.4").is_dir():
            self.assertIn("/ux0:/data/VitaCloudSave/vitacloud_ui_214.suprx",deploy.release_files(restore_214=True))
        if (ROOT/"backups/2.1.3").is_dir():
            self.assertIn("/ux0:/data/VitaCloudSave/vitacloud_ui_213.suprx",deploy.release_files(restore_213=True))
        if (ROOT/"backups/2.1.2").is_dir():
            self.assertIn("/ux0:/data/VitaCloudSave/vitacloud_ui_212.suprx",deploy.release_files(restore_212=True))
        if (ROOT/"backups/2.1.1").is_dir():
            self.assertIn("/ux0:/data/VitaCloudSave/vitacloud_ui_211.suprx",deploy.release_files(restore_211=True))

if __name__=="__main__":
    unittest.main(verbosity=2)
