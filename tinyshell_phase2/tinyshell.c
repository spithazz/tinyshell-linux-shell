#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <errno.h>
#include <fcntl.h>

extern char **environ;

void strip_newline(char *line)
{
	size_t len = strlen(line);
	if (len > 0 && line[len - 1] == '\n') {
		line[len - 1] = '\0';
	}
}

int parse_line(char *line, char **argv, int max_args)
{
	int argc = 0;
	char *token = strtok(line, " \t");

	while (token != NULL && argc < max_args - 1) {
		argv[argc] = token;
		argc++;
		token = strtok(NULL, " \t");
	}
	argv[argc] = NULL;
	return argc;
}

char *find_executable(const char *cmd)
{
	if (strchr(cmd, '/')) {
		if (access(cmd, X_OK) == 0) {
			return strdup(cmd);
		} else {
			return NULL;
		}
	}

	char *path_env = getenv("PATH");
	if (!path_env) {
		return NULL;
	}

	char *path_copy = strdup(path_env);
	if (!path_copy) {
		return NULL;
	}

	char *save_ptr = NULL;
	char *dir = strtok_r(path_copy, ":", &save_ptr);

	while (dir != NULL) {
		size_t len = strlen(dir) + 1 + strlen(cmd) + 1;
		char *full_path = (char *)malloc(len);

		if (!full_path) {
			free(path_copy);
			return NULL;
		}

		snprintf(full_path, len, "%s/%s", dir, cmd);

		if (access(full_path, X_OK) == 0) {
			free(path_copy);
			return full_path;
		}

		free(full_path);
		dir = strtok_r(NULL, ":", &save_ptr);
	}

	free(path_copy);
	return NULL;
}

/*
 * parse_redirection:
 * Ελέγχει αν υπάρχει > ή >> στα ορίσματα.
 * Επιστρέφει: 0 = καμία ανακατεύθυνση, 1 = >, 2 = >>
 * Αποθηκεύει το όνομα αρχείου στο outfile.
 */
int parse_redirection(char **argv, char **outfile)
{
	*outfile = NULL;
	
	for (int i = 0; argv[i] != NULL; i++) {
		if (strcmp(argv[i], ">>") == 0) {
			if (argv[i + 1] != NULL) {
				*outfile = argv[i + 1];
				argv[i] = NULL;
				return 2;
			}
		} else if (strcmp(argv[i], ">") == 0) {
			if (argv[i + 1] != NULL) {
				*outfile = argv[i + 1];
				argv[i] = NULL;
				return 1;
			}
		}
	}
	return 0;
}

/*
 * count_pipes:
 * Μετράει πόσα pipes υπάρχουν στη γραμμή.
 */
int count_pipes(char *line)
{
	int count = 0;
	for (int i = 0; line[i] != '\0'; i++) {
		if (line[i] == '|') {
			count++;
		}
	}
	return count;
}

/*
 * execute_single_command:
 * Εκτελεί μία εντολή με πιθανή ανακατεύθυνση εξόδου.
 */
void execute_single_command(char **argv, int redir_type, char *outfile)
{
	char *cmd_path = find_executable(argv[0]);
	if (!cmd_path) {
		fprintf(stderr, "TinyShell: command not found: %s\n", argv[0]);
		return;
	}

	pid_t pid = fork();

	if (pid < 0) {
		perror("fork");
		free(cmd_path);
		return;
	} else if (pid == 0) {
		/* Child process */
		
		/* Ανακατεύθυνση εξόδου αν χρειάζεται */
		if (redir_type > 0 && outfile != NULL) {
			int fd;
			if (redir_type == 1) {
				/* > : δημιουργία/αντικατάσταση αρχείου */
				fd = open(outfile, O_WRONLY | O_CREAT | O_TRUNC, 0644);
			} else {
				/* >> : προσθήκη στο αρχείο */
				fd = open(outfile, O_WRONLY | O_CREAT | O_APPEND, 0644);
			}
			
			if (fd < 0) {
				perror("open");
				_exit(1);
			}
			
			dup2(fd, STDOUT_FILENO);
			close(fd);
		}

		execve(cmd_path, argv, environ);
		perror("execve");
		_exit(1);
	} else {
		/* Parent process */
		int status;
		if (waitpid(pid, &status, 0) == -1) {
			perror("waitpid");
		} else {
			if (WIFEXITED(status)) {
				int code = WEXITSTATUS(status);
				printf("[TinyShell] Process %d exited with status %d\n", pid, code);
			} else if (WIFSIGNALED(status)) {
				int sig = WTERMSIG(status);
				printf("[TinyShell] Process %d terminated by signal %d\n", pid, sig);
			}
		}
		free(cmd_path);
	}
}

/*
 * execute_pipeline:
 * Εκτελεί μια αλυσίδα εντολών με pipes.
 * Υποστηρίζει και ανακατεύθυνση στο τέλος.
 */
void execute_pipeline(char *line)
{
	char *commands[128];
	int num_commands = 0;
	
	/* Χωρίζουμε τη γραμμή σε εντολές με βάση το | */
	char *cmd = strtok(line, "|");
	while (cmd != NULL && num_commands < 128) {
		commands[num_commands] = cmd;
		num_commands++;
		cmd = strtok(NULL, "|");
	}

	/* Δημιουργούμε pipes */
	int pipes[num_commands - 1][2];
	for (int i = 0; i < num_commands - 1; i++) {
		if (pipe(pipes[i]) == -1) {
			perror("pipe");
			return;
		}
	}

	pid_t pids[num_commands];

	for (int i = 0; i < num_commands; i++) {
		/* Parse την τρέχουσα εντολή */
		char *argv[128];
		char *cmd_copy = strdup(commands[i]);
		parse_line(cmd_copy, argv, 128);

		if (argv[0] == NULL) {
			free(cmd_copy);
			continue;
		}

		/* Έλεγχος για ανακατεύθυνση (μόνο στην τελευταία εντολή) */
		char *outfile = NULL;
		int redir_type = 0;
		if (i == num_commands - 1) {
			redir_type = parse_redirection(argv, &outfile);
		}

		char *cmd_path = find_executable(argv[0]);
		if (!cmd_path) {
			fprintf(stderr, "TinyShell: command not found: %s\n", argv[0]);
			free(cmd_copy);
			continue;
		}

		pids[i] = fork();

		if (pids[i] < 0) {
			perror("fork");
			free(cmd_path);
			free(cmd_copy);
			continue;
		} else if (pids[i] == 0) {
			/* Child process */

			/* Αν δεν είναι η πρώτη εντολή, διάβασε από το προηγούμενο pipe */
			if (i > 0) {
				dup2(pipes[i - 1][0], STDIN_FILENO);
			}

			/* Αν δεν είναι η τελευταία εντολή, γράψε στο επόμενο pipe */
			if (i < num_commands - 1) {
				dup2(pipes[i][1], STDOUT_FILENO);
			}

			/* Ανακατεύθυνση εξόδου αν είναι η τελευταία εντολή */
			if (i == num_commands - 1 && redir_type > 0 && outfile != NULL) {
				int fd;
				if (redir_type == 1) {
					fd = open(outfile, O_WRONLY | O_CREAT | O_TRUNC, 0644);
				} else {
					fd = open(outfile, O_WRONLY | O_CREAT | O_APPEND, 0644);
				}
				if (fd < 0) {
					perror("open");
					_exit(1);
				}
				dup2(fd, STDOUT_FILENO);
				close(fd);
			}

			/* Κλείσιμο όλων των pipes στο child */
			for (int j = 0; j < num_commands - 1; j++) {
				close(pipes[j][0]);
				close(pipes[j][1]);
			}

			execve(cmd_path, argv, environ);
			perror("execve");
			_exit(1);
		}

		free(cmd_path);
		free(cmd_copy);
	}

	/* Ο parent κλείνει όλα τα pipes */
	for (int i = 0; i < num_commands - 1; i++) {
		close(pipes[i][0]);
		close(pipes[i][1]);
	}

	/* Περιμένουμε όλα τα παιδιά */
	for (int i = 0; i < num_commands; i++) {
		int status;
		if (waitpid(pids[i], &status, 0) != -1) {
			if (WIFEXITED(status)) {
				printf("[TinyShell] Process %d exited with status %d\n", 
				       pids[i], WEXITSTATUS(status));
			} else if (WIFSIGNALED(status)) {
				printf("[TinyShell] Process %d terminated by signal %d\n", 
				       pids[i], WTERMSIG(status));
			}
		}
	}
}

int main(void)
{
	char *line = NULL;
	size_t line_cap = 0;
	ssize_t line_len;

	const int MAX_ARGS = 128;
	char *argv[MAX_ARGS];

	for (;;) {
		printf("TinyShell> ");
		fflush(stdout);

		line_len = getline(&line, &line_cap, stdin);
		if (line_len == -1) {
			printf("\nExiting TinyShell (EOF)\n");
			break;
		}

		strip_newline(line);

		if (line[0] == '\0') {
			continue;
		}

		/* Έλεγχος για exit */
		if (strcmp(line, "exit") == 0) {
			printf("Exiting TinyShell (exit command)\n");
			break;
		}

		/* Έλεγχος αν υπάρχουν pipes */
		if (strchr(line, '|') != NULL) {
			execute_pipeline(line);
		} else {
			/* Απλή εντολή (με πιθανή ανακατεύθυνση) */
			char *line_copy = strdup(line);
			int argc = parse_line(line_copy, argv, MAX_ARGS);
			
			if (argc == 0) {
				free(line_copy);
				continue;
			}

			char *outfile = NULL;
			int redir_type = parse_redirection(argv, &outfile);

			execute_single_command(argv, redir_type, outfile);
			free(line_copy);
		}
	}

	free(line);
	return 0;
}
