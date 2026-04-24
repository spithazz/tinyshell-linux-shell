#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <errno.h>

/* Θα το χρησιμοποιήσουμε για να περάσουμε το περιβάλλον στην execve */
extern char **environ;

/*
 * strip_newline:
 * Αν η γραμμή line τελειώνει σε '\n', τον αφαιρεί.
 */
void strip_newline(char *line)
{
	size_t len = strlen(line);

	if (len > 0 && line[len - 1] == '\n') {
		line[len - 1] = '\0';
	}
}

/*
 * parse_line:
 * Κάνει parsing της γραμμής line σε ορίσματα (argv),
 * χωρίζοντας με βάση space ή tab.
 * Επιστρέφει τον αριθμό των ορισμάτων (argc).
 */
int parse_line(char *line, char **argv, int max_args)
{
	int   argc  = 0;
	char *token = strtok(line, " \t");

	while (token != NULL && argc < max_args - 1) {
		argv[argc] = token;
		argc++;
		token = strtok(NULL, " \t");
	}

	/* execve περιμένει NULL στο τέλος του πίνακα */
	argv[argc] = NULL;

	return argc;
}

/*
 * find_executable:
 * Δέχεται μια εντολή cmd (π.χ. "ls") και:
 * - Αν περιέχει '/', ελέγχει αν είναι εκτελέσιμο το ίδιο το path.
 * - Αλλιώς, ψάχνει σε όλους τους φακέλους του PATH για εκτελέσιμο
 *   με αυτό το όνομα.
 * Επιστρέφει δυναμικά δεσμευμένο string με το πλήρες path ή NULL.
 */
char *find_executable(const char *cmd)
{
	/* Αν ο χρήστης έδωσε ήδη path (π.χ. ./prog ή /usr/bin/ls) */
	if (strchr(cmd, '/')) {
		if (access(cmd, X_OK) == 0) {
			return strdup(cmd);
		} else {
			return NULL;
		}
	}

	/* Παίρνουμε το PATH από το περιβάλλον */
	char *path_env = getenv("PATH");
	if (!path_env) {
		return NULL;
	}

	/* Κάνουμε αντίγραφο γιατί η strtok θα το τροποποιήσει */
	char *path_copy = strdup(path_env);
	if (!path_copy) {
		return NULL;
	}

	char *save_ptr = NULL;
	char *dir      = strtok_r(path_copy, ":", &save_ptr);

	while (dir != NULL) {
		/* Χτίζουμε string "dir/cmd" */
		size_t len       = strlen(dir) + 1 + strlen(cmd) + 1;
		char  *full_path = (char *) malloc(len);

		if (!full_path) {
			free(path_copy);
			return NULL;
		}

		snprintf(full_path, len, "%s/%s", dir, cmd);

		/* Αν είναι εκτελέσιμο, το επιστρέφουμε */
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
 * Συνάρτηση main:
 * - Βασικός βρόχος του TinyShell.
 * - Εκτυπώνει prompt
 * - Διαβάζει γραμμή από stdin
 * - Κάνει parsing σε argv
 * - Υλοποιεί την εντολή exit
 * - Βρίσκει και εκτελεί εντολές μέσω fork() + execve()
 * - Αναφέρει κωδικό εξόδου ή signal τερματισμού.
 */
int main(void)
{
	char   *line     = NULL; /* buffer γραμμής που γεμίζει η getline */
	size_t  line_cap = 0;    /* δεσμευμένη χωρητικότητα του buffer */
	ssize_t line_len;        /* μήκος γραμμής που διάβασε η getline */

	const int MAX_ARGS = 128;
	char     *argv[MAX_ARGS];

	for (;;) {
		printf("TinyShell> ");
		fflush(stdout);

		/* Διαβάζουμε μία γραμμή από το stdin */
		line_len = getline(&line, &line_cap, stdin);
		if (line_len == -1) {
			/* EOF ή σφάλμα ανάγνωσης */
			printf("\nExiting TinyShell (EOF)\n");
			break;
		}

		/* Αφαιρούμε το τελικό '\n' για πιο εύκολο parsing */
		strip_newline(line);

		/* Αν ο χρήστης πάτησε μόνο Enter, συνεχίζουμε στον επόμενο γύρο */
		if (line[0] == '\0') {
			continue;
		}

		/* Μετατρέπουμε τη γραμμή σε argv[] */
		int argc = parse_line(line, argv, MAX_ARGS);
		if (argc == 0) {
			continue;
		}

		/* Built-in εντολή exit */
		if (strcmp(argv[0], "exit") == 0) {
			printf("Exiting TinyShell (exit command)\n");
			break;
		}

		/* Εύρεση πλήρους path της εντολής */
		char *cmd_path = find_executable(argv[0]);
		if (!cmd_path) {
			fprintf(stderr, "TinyShell: command not found: %s\n", argv[0]);
			continue;
		}

		/* Δημιουργία θυγατρικής διεργασίας */
		pid_t pid = fork();

		if (pid < 0) {
			perror("fork");
			free(cmd_path);
			continue;
		} else if (pid == 0) {
			/* Child process: εκτελεί την εντολή */
			execve(cmd_path, argv, environ);

			/* Αν επιστρέψει εδώ, η execve απέτυχε */
			perror("execve");
			_exit(1);
		} else {
			/* Parent process: περιμένει το παιδί να τελειώσει */
			int status;

			if (waitpid(pid, &status, 0) == -1) {
				perror("waitpid");
			} else {
				if (WIFEXITED(status)) {
					int code = WEXITSTATUS(status);
					printf("[TinyShell] Process %d exited with status %d\n",
					       pid, code);
				} else if (WIFSIGNALED(status)) {
					int sig = WTERMSIG(status);
					printf("[TinyShell] Process %d terminated by signal %d\n",
					       pid, sig);
				}
			}

			free(cmd_path);
		}
	}

	free(line);
	return 0;
}

