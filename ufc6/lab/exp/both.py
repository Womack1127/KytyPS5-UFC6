import sys,subprocess,os
t=sys.argv[2]+'.tmp'
subprocess.check_call([sys.executable,'-I',os.path.join(os.path.dirname(sys.argv[0]),'nobounds.py'),sys.argv[1],t])
subprocess.check_call([sys.executable,'-I',os.path.join(os.path.dirname(sys.argv[0]),'uniform.py'),t,sys.argv[2]])
