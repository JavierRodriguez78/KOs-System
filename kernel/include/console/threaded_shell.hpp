#ifndef __KOS__CONSOLE__THREADED_SHELL_H
#define __KOS__CONSOLE__THREADED_SHELL_H

#include <common/types.hpp>
#include <process/sync.hpp>

using namespace kos::common;

namespace kos {
    namespace console {

    // Use process-level synchronization primitives

        static const uint32_t SHELL_BUFFER_SIZE = 256;

        // Threaded shell implementation
        class ThreadedShell {
        private:
            char input_buffer[SHELL_BUFFER_SIZE];
            uint32_t input_buffer_pos;
            uint32_t shell_thread_id;
            uint32_t command_count;
            
            kos::process::Mutex* shell_mutex;
            volatile bool input_ready;
            volatile bool prompt_redraw_requested; // terminal was cleared/reopened
            int32_t terminal;                      // graphical terminal it reads from / writes to (-1: any)
            volatile bool stop_requested;          // its window was closed
            volatile bool running_command;         // a command line is executing
            char cwd[128];                         // this shell's working directory
            // Command lines to run as if typed (e.g. a program started by the IDE)
            static constexpr int kQueueLines = 4;
            char queued[kQueueLines][160];
            volatile int queued_head = 0, queued_tail = 0;
            
            // Internal methods
            void ShowWelcome();
            void MainLoop();
            void ShowPrompt();
            void WaitForInput();
            void ExecuteCommand();      // one command line, serialized with other shells
            void RunCommandLine();
            void ParseCommandLine(const char* cmdline, char* command, char* args);
            uint32_t CreateCommandThread(const char* command, const char* args);
            void* GetCommandEntryPoint(const char* command);
            
        public:
            ThreadedShell();
            ~ThreadedShell();
            
            // Shell management
            bool Initialize();
            void Start();
            
            // Input handling
            void OnKeyPressed(char key);
            // Ask the shell thread to print its prompt (and pending input) again.
            void RequestPromptRedraw() { prompt_redraw_requested = true; }
            // Graphical terminal of this shell (-1 = whichever is current)
            void SetTerminal(int32_t term) { terminal = term; }
            int32_t GetTerminal() const { return terminal; }
            // Make Start() return (the terminal window was closed)
            void RequestStop() { stop_requested = true; input_ready = true; }
            // Run line as if the user typed it, after the lines already queued.
            // Returns false if the queue is full.
            bool QueueCommand(const char* line);
            // True while a command runs: keys then belong to the program
            bool IsRunningCommand() const { return running_command; }
            
            // Status
            void GetStatus(uint32_t* total_commands, uint32_t* active_threads) const;
            uint32_t GetShellThreadId() const { return shell_thread_id; }
            uint32_t GetCommandCount() const { return command_count; }
        };

        // Global threaded shell instance
        extern ThreadedShell* g_threaded_shell;

        // Shell API
        namespace ThreadedShellAPI {
            bool InitializeShell();
            void StartShell();
            void ProcessKeyInput(char key);
            void RequestPromptRedraw();
            void ShowShellStatus();
            // One shell per graphical terminal: start a shell thread for term
            bool SpawnShellForTerminal(int32_t term);
            // Shell reading the terminal shown in window winId (nullptr if none)
            ThreadedShell* ShellForWindow(uint32_t winId);
            // Stop the shell of term (its window is gone)
            void StopShellForTerminal(int32_t term);
            // Programs share the argv/cwd/key state of the sys API, so one
            // command line runs at a time in the whole system. Kernel code
            // that runs programs (the IDE's builds) takes the same turn.
            // owner: a thread id; waits while another owner runs. Returns
            // false if *cancel became true while waiting.
            bool AcquireExecTurn(uint32_t owner, volatile bool* cancel = nullptr);
            void ReleaseExecTurn(uint32_t owner);
            // True while some command line or program is running
            bool ExecTurnBusy();
        }

    } // namespace console
} // namespace kos

#endif // __KOS__CONSOLE__THREADED_SHELL_H