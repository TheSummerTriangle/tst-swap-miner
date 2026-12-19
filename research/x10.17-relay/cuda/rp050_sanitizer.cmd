@echo off
rem Environment (required): X10_RP047_ROOT (rp-047 workspace), X10_SANITIZER (compute-sanitizer.exe)
if "%X10_RP047_ROOT%"=="" (echo set X10_RP047_ROOT & exit /b 2)
if "%X10_SANITIZER%"=="" (echo set X10_SANITIZER & exit /b 2)
set CUDA_VISIBLE_DEVICES=0
set R=%X10_RP047_ROOT%
set B=%R%\out\control_padfix_relay\tst_x10_swap.exe
set SAN=%X10_SANITIZER%
if not exist %R%\results\relay\sanitizer mkdir %R%\results\relay\sanitizer
cd /d %R%
echo === memcheck w2 nonce 0 ===
%SAN% --tool memcheck --error-exitcode 9 --target-processes all %B% 0 1 --workers 2 --timeout-ms 55000 > results\relay\sanitizer\memcheck-w2-0.log 2>&1
echo MEMCHECK_W2_0=%ERRORLEVEL%
echo === memcheck w2 nonce 41 ===
%SAN% --tool memcheck --error-exitcode 9 --target-processes all %B% 41 1 --workers 2 --timeout-ms 55000 > results\relay\sanitizer\memcheck-w2-41.log 2>&1
echo MEMCHECK_W2_41=%ERRORLEVEL%
echo === memcheck w2 nonce 41 serial ===
%SAN% --tool memcheck --error-exitcode 9 --target-processes all %B% 41 1 --serial --timeout-ms 55000 > results\relay\sanitizer\memcheck-w2-41-serial.log 2>&1
echo MEMCHECK_W2_41_SERIAL=%ERRORLEVEL%
echo === memcheck w1 nonce 41 ===
%SAN% --tool memcheck --error-exitcode 9 --target-processes all %B% 41 1 --workers 1 --timeout-ms 55000 > results\relay\sanitizer\memcheck-w1-41.log 2>&1
echo MEMCHECK_W1_41=%ERRORLEVEL%
echo === racecheck w2 RecoveryHashed nonce 41 ===
%SAN% --tool racecheck --error-exitcode 9 --target-processes all --kernel-name kns=RecoveryHashed %B% 41 1 --workers 2 --timeout-ms 600000 > results\relay\sanitizer\racecheck-w2-41.log 2>&1
echo RACECHECK_W2_41=%ERRORLEVEL%
echo === cancellation w2 100ms ===
%B% 0 96 --workers 2 --timeout-ms 100 > results\relay\cancel-w2-100.log 2>&1
echo CANCEL_W2_100=%ERRORLEVEL%
echo === cancellation w2 600ms ===
%B% 0 96 --workers 2 --timeout-ms 600 > results\relay\cancel-w2-600.log 2>&1
echo CANCEL_W2_600=%ERRORLEVEL%
echo SANITIZER_DONE
