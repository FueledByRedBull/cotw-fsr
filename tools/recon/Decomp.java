// Ghidra headless script: decompile functions at the given hex addresses (no prior analysis needed).
// Args: <outfile> <hexaddr> [hexaddr...]   See tools/recon/README.md for the command.
import ghidra.app.script.GhidraScript;
import ghidra.app.cmd.disassemble.DisassembleCommand;
import ghidra.app.decompiler.*;
import ghidra.program.model.address.*;
import ghidra.program.model.listing.*;
import java.io.*;

public class Decomp extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        PrintWriter out = new PrintWriter(new FileWriter(args[0], true));
        DecompInterface di = new DecompInterface();
        di.openProgram(currentProgram);
        for (int i = 1; i < args.length; i++) {
            Address a = toAddr(Long.parseUnsignedLong(args[i].replace("0x", ""), 16));
            Function f = getFunctionAt(a);
            if (f == null) {
                new DisassembleCommand(a, null, true).applyTo(currentProgram, monitor);
                f = createFunction(a, null);
            }
            if (f == null) { out.println("// failed to create function at " + a); continue; }
            // make sure callees exist as functions so calls print as FUN_xxx
            for (Instruction ins : currentProgram.getListing().getInstructions(f.getBody(), true)) {
                if (ins.getFlowType().isCall()) {
                    for (Address t : ins.getFlows()) {
                        if (getFunctionAt(t) == null) {
                            new DisassembleCommand(t, null, true).applyTo(currentProgram, monitor);
                            createFunction(t, null);
                        }
                    }
                }
            }
            DecompileResults r = di.decompileFunction(f, 120, monitor);
            out.println("// ===== " + a);
            out.println(r.decompileCompleted() ? r.getDecompiledFunction().getC() : "// decompile failed: " + r.getErrorMessage());
        }
        out.close();
    }
}
