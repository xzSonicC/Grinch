// Attach helper: runs in a short-lived javaw process and uses the JDK's own
// jdk.attach API (native pipe protocol, stub injection, the works) to load the
// agent jar into the game JVM, then exits. Compiled into the same jar as Agent.
//
//   javaw -cp <grinch-agent.jar> grinch.agent.Attach <pid> <agentJarAbsPath> port=7866
package grinch.agent;

import com.sun.tools.attach.VirtualMachine;

public final class Attach {
  public static void main(String[] args) throws Exception {
    if (args.length < 2) {
      System.err.println("usage: grinch.agent.Attach <pid> <agent-jar> [options]");
      System.exit(2);
    }
    VirtualMachine vm = VirtualMachine.attach(args[0].trim());
    try {
      vm.loadAgent(args[1], args.length > 2 ? args[2] : "");
    } finally {
      vm.detach();
    }
    System.out.println("[GRINCH] attached to " + args[0]);
  }
}
