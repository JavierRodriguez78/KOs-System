#ifndef __KOS__CONSOLE__THREADED_SHELL_H
#define __KOS__CONSOLE__THREADED_SHELL_H

#include <common/types.hpp>
#include <process/sync.hpp>
#include <console/line_history.hpp>

using namespace kos::common;

namespace kos {
    namespace console {

    // Use process-level synchronization primitives

        static const uint32_t SHELL_BUFFER_SIZE = 256;

        // Threaded shell implementation
        class ThreadedShell {
        private:
            char input_buffer[SHELL_BUFFER_SIZE];
            bool lineOverflow = false;
            uint32_t input_buffer_pos;
            uint32_t shell_thread_id;
            uint32_t command_count;
            
            kos::process::Mutex* shell_mutex;
            volatile bool input_ready;
            volatile bool prompt_redraw_requested; // terminal was cleared/reopened
            int32_t terminal;                      // graphical terminal it reads from / writes to (-1: any)
            volatile bool stop_requested;          // its window was closed
            bool finished = false;
            volatile bool running_command;         // a command line is executing
            char cwd[128];                         // this shell's working directory
            // Command lines to run as if typed (e.g. a program started by the IDE)
            static constexpr int kQueueLines = 4;
            struct QueuedLine { char text[160], cwd[128]; };
            QueuedLine queued[kQueueLines];
            bool queued_command = false; // No stdin for queued jobs.
            char launch_cwd[128]{}; // Nonempty only for an IDE project launch.
            uint32_t queued_head = 0, queued_tail = 0;
            bool Enqueue(const char* line, const char* working_dir);
            void ReplaceLine(const char* line);
            
            // Internal methods
            void ShowWelcome();
            void MainLoop();
            void ShowPrompt();
            void WaitForInput();
            void ExecuteCommand();      // one command line, serialized with other shells
            void RunCommandLine();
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
            // The lines run in this shell's terminal (Up and Down)
            LineHistory& History();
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
            // Queue directory and ELF command together; a failed chdir never runs the ELF.
            bool QueueProgram(const char* line, const char* working_dir);
            bool QueueIsolatedKcc(const char* line, const char* working_dir);
            // True while a command runs: keys then belong to the program
            bool IsRunningCommand() const { return running_command; }
            void MarkFinished() { __atomic_store_n(&finished, true, __ATOMIC_RELEASE); }
            bool IsFinished() const { return __atomic_load_n(&finished, __ATOMIC_ACQUIRE); }
            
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
            void ReapClosedTerminals();
        }

    } // namespace console
} // namespace kos

#endif // __KOS__CONSOLE__THREADED_SHELL_H