#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <netdb.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <ctype.h>
#include "utils/base64.h"

#define BUFF_SIZE 8192
#define AUTH_BUFF_SIZE 512
#define BOUNDARY "F7O14CNXPy2SOGH"
#define ERR_EXIT(a) \
    {               \
        perror(a);  \
        exit(1);    \
    }
#define FILEDIR "files/"

void print_usage_and_exit()
{
    fprintf(stderr, "Usage: ./client [host] [port] [username:password]\n");
    return;
}

void url_encode(const char *src, char *dest, size_t dest_size)
{
    char hex[] = "0123456789ABCDEF";
    size_t dest_index = 0;

    for (size_t i = 0; src[i] != '\0' && dest_index < dest_size - 1; i++)
    {
        unsigned char c = src[i];

        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~')
        {
            // Unreserved characters: add directly
            dest[dest_index++] = c;
        }
        else
        {
            // Encode special characters as %XX
            if (dest_index + 3 < dest_size)
            {
                dest[dest_index++] = '%';
                dest[dest_index++] = hex[c >> 4];   // High nibble
                dest[dest_index++] = hex[c & 0x0F]; // Low nibble
            }
            else
            {
                // No space left in destination buffer
                break;
            }
        }
    }
    dest[dest_index] = '\0'; // Null-terminate the destination
}

const char *get_mime_type(const char *filename)
{
    const char *ext = strrchr(filename, '.'); // Find the last occurrence of '.'
    if (!ext || ext == filename)
        return "text/plain"; // Default MIME type

    // Map file extensions to MIME types
    if (strcmp(ext, ".html") == 0 || strcmp(ext, ".rhtml") == 0)
        return "text/html";
    if (strcmp(ext, ".mp4") == 0 || strcmp(ext, ".m4v") == 0)
        return "video/mp4";
    if (strcmp(ext, ".m4s") == 0)
        return "video/iso.segment";
    if (strcmp(ext, ".m4a") == 0)
        return "audio/mp4";
    if (strcmp(ext, ".mpd") == 0)
        return "application/dash+xml";

    // Default to text/plain for unknown types
    return "text/plain";
}

void get_file(int sockfd, char *buffer, const char *file_name, const char *host, int port, const char *auth_header)
{
    char encoded_filename[512];
    url_encode(file_name, encoded_filename, sizeof(encoded_filename));
    // printf("file_name:%s\nencoded filename:%s\n", file_name, encoded_filename);

    // Prepare HTTP GET request
    snprintf(buffer, BUFF_SIZE,
             "GET /api/file/%s HTTP/1.1\r\n"
             "Host: %s:%d\r\n"
             "User-Agent: CN2024Client/1.0\r\n"
             "Connection: keep-alive\r\n\r\n",
             encoded_filename, host, port);

    // printf("Request:\n%s", buffer);
    send(sockfd, buffer, strlen(buffer), 0);

    
    char response[BUFF_SIZE + 1];
    response[BUFF_SIZE] = '\0';
    FILE *file = NULL;
    int header_parsed = 0;
    long content_length = -1;

    // printf("Server Response:\n");

    // Open the file for writing in binary mode
    char filename[512];
    snprintf(filename, sizeof(filename), FILEDIR"%s", file_name);
    file = fopen(filename, "wb");
    if (!file)
    {
        // perror("Error opening file");
        fprintf(stderr, "Command failed.\n");
        return;
    }

    ssize_t bytes_recv;
    while ((bytes_recv = recv(sockfd, response, BUFF_SIZE, 0)) > 0)
    {
        // printf("%s", response);
        if (!header_parsed)
        {
            if(strncmp(response, "HTTP/1.1 200", 12) != 0){
                fprintf(stderr, "Command failed.\n");
                return;
            }
            char *header_end = strstr(response, "\r\n\r\n");
            if (header_end != NULL)
            {
                header_parsed = 1;
                header_end += 4; // Move past the header delimiter = file_data_start

                char *content_length_str = strstr(response, "Content-Length: ");
                if (content_length_str != NULL)
                {
                    sscanf(content_length_str, "Content-Length: %ld", &content_length);
                }
                // printf("content length = %ld\n", content_length);
                fwrite(header_end, 1, bytes_recv - (header_end - response), file);
                content_length -= (bytes_recv - (header_end - response));
            }
        }
        else
        {
            fwrite(response, 1, bytes_recv, file);
            content_length -= bytes_recv;
        }

        if(content_length == 0){
            fclose(file);
            printf("Command succeeded.\n");
            break;
        }
    }
}

char *get_file_name(const char *file_path) {
    const char *last_slash = strrchr(file_path, '/');
    return (last_slash) ? (char *)(last_slash + 1) : (char *)file_path;
}

void print_buffer_with_raw_newline(const char *buffer) {
    // Loop through the buffer and process each character
    printf("Print full buffer:\n");
    for (int i = 0; buffer[i] != '\0'; i++) {
        if (buffer[i] == '\n') {
            printf("\\n");  // Print the raw '\n' as the string "\n"
        } else if (buffer[i] == '\r') {
            printf("\\r");  // Print the raw '\r' as the string "\r"
        } else {
            printf("%c", buffer[i]);  // Print other characters normally
        }
    }
}

void put_file(int sockfd, char *buffer, const char *file_path, const char *host, int port, const char *auth_header, int is_video)
{
    char first_boundary[BUFF_SIZE];
    char final_boundary[512];
    char *header = buffer;

    int fd = open(file_path, O_RDONLY);
    if (fd == -1)
    {
        // perror("Error opening file");
        fprintf(stderr, "Command failed.\n");
        return;
    }

    struct stat file_stat;
    if (fstat(fd, &file_stat) == -1)
    {
        // perror("Error getting file stats");
        close(fd);
        fprintf(stderr, "Command failed.\n");
        return;
    }
    off_t file_size = file_stat.st_size;
    // printf("file size = %ld\n", file_size);

    char *file_name = get_file_name(file_path);
    // Construct the first boundary
    snprintf(first_boundary, BUFF_SIZE,
             "--%s\r\n"
             "Content-Disposition: form-data; name=\"upfile\"; filename=\"%s\"\r\n"
             "Content-Type: %s\r\n\r\n",
             BOUNDARY, file_name, get_mime_type(file_name));
    
    // Construct the final boundary to mark the end of the multipart form
    snprintf(final_boundary, 512, "\r\n--%s--\r\n", BOUNDARY);

    off_t total_content_length = (off_t)strlen(first_boundary) + file_size + (off_t)strlen(final_boundary);

    // Prepare the headers
    if (is_video)
    {
        snprintf(header, BUFF_SIZE,
                 "POST /api/video HTTP/1.1\r\n"
                 "Host: %s:%d\r\n"
                 "User-Agent: CN2024Client/1.0\r\n"
                 "Connection: keep-alive\r\n"
                 "%s"                          // auth_header includes "\r\n" at the end
                 "Content-Length: %jd\r\n"     
                 "Content-Type: multipart/form-data; boundary=%s\r\n\r\n",
                 host, port, auth_header,     
                 total_content_length, BOUNDARY);
    }
    else
    {
        snprintf(header, BUFF_SIZE,
                 "POST /api/file HTTP/1.1\r\n"
                 "Host: %s:%d\r\n"
                 "User-Agent: CN2024Client/1.0\r\n"
                 "Connection: keep-alive\r\n"
                 "%s"                          
                 "Content-Length: %jd\r\n"     
                 "Content-Type: multipart/form-data; boundary=%s\r\n\r\n",
                 host, port, auth_header,     
                 total_content_length, BOUNDARY);
    }

    // Calculate the size of the complete data to be sent (header + first boundary + file data + final boundary)
    size_t buffer_size = strlen(header) + strlen(first_boundary) + file_size + strlen(final_boundary);

    // Allocate a larger buffer to hold all data
    char *full_buffer = malloc(buffer_size);
    if (!full_buffer)
    {
        perror("Memory allocation failed");
        close(fd);
        return;
    }

    // Copy the header into the full buffer
    memcpy(full_buffer, header, strlen(header));

    // Copy the first boundary into the full buffer
    memcpy(full_buffer + strlen(header), first_boundary, strlen(first_boundary));

    // Read the file content and copy it into the full buffer
    ssize_t bytes_read = 0;
    size_t file_offset = strlen(header) + strlen(first_boundary);
    while ((bytes_read = read(fd, full_buffer + file_offset, 150000)) > 0)
    {
        file_offset += bytes_read;
    }

    // Copy the final boundary into the full buffer
    memcpy(full_buffer + file_offset, final_boundary, strlen(final_boundary));

    // printf("full_buffer:%s\n", full_buffer);
    // print_buffer_with_raw_newline(full_buffer);
    ssize_t total_sent = send(sockfd, full_buffer, buffer_size, 0);
    if (total_sent == -1)
    {
        perror("Error sending data");
        free(full_buffer);
        close(fd);
        return;
    }

    free(full_buffer);
    close(fd);

    memset(buffer, 0, BUFF_SIZE);
    recv(sockfd, buffer, BUFF_SIZE, 0);
    
    if (strncmp(buffer, "HTTP/1.1 200", 12) != 0)
    {
        fprintf(stderr, "Command failed.\n");
    }
    else
    {
        printf("Command succeeded.\n");
    }
}


int main(int argc, char *argv[])
{
    if (argc < 3 || argc > 4)
    {
        print_usage_and_exit();
        return -1;
    }

    if (mkdir("files", 0777) && errno != EEXIST)
    {
        perror("Failed to create directory files");
        return -1;
    }

    char *host = argv[1];
    int port = atoi(argv[2]);
    char *auth = argc == 4 ? argv[3] : NULL;
    // printf("auth=%s#\n", auth);

    int sockfd;
    struct sockaddr_in server_addr;
    struct hostent *he;
    char input[BUFF_SIZE];
    char buffer[BUFF_SIZE + 1];
    buffer[BUFF_SIZE] = '\0';
    char auth_header[AUTH_BUFF_SIZE] = {0};

    // Resolve host
    if ((he = gethostbyname(host)) == NULL)
    {
        ERR_EXIT("gethostbyname()");
    }

    // Get socket file descriptor
    if ((sockfd = socket(AF_INET, SOCK_STREAM, 0)) < 0)
    {
        ERR_EXIT("socket()");
    }

    // Set server address
    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(port);
    memcpy(&server_addr.sin_addr, he->h_addr, he->h_length);

    // Connect to the server
    if (connect(sockfd, (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0)
    {
        ERR_EXIT("connect()");
    }

    // Prepare authorization header if credentials provided
    if (auth)
    {
        // printf("in auth, auth=%s#", auth);
        size_t encoded_len = 0;
        char *encoded_auth = base64_encode((unsigned char *)auth, strlen(auth), &encoded_len);
        if (!encoded_auth)
        {
            fprintf(stderr, "Base64 encoding failed\n");
            return -1;
        }
        encoded_auth[encoded_len] = '\0';
        // printf("encoded=%s#\n", encoded_auth);
        snprintf(auth_header, sizeof(auth_header), "Authorization: Basic %s\r\n", encoded_auth);
        // printf("header=%s#\n", auth_header);
        free(encoded_auth);

        snprintf(buffer, BUFF_SIZE,
                 "GET /upload/file HTTP/1.1\r\n"
                 "Host: %s:%d\r\n"
                 "User-Agent: CN2024Client/1.0\r\n"
                 "Connection: keep-alive\r\n"
                 "%s"
                 "\r\n",
                 host, port, auth_header);
        // printf("Request:\n%s", buffer);
        // Send request and receive response
        send(sockfd, buffer, strlen(buffer), 0);

        char response[BUFF_SIZE];
        // ssize_t n;
        recv(sockfd, response, BUFF_SIZE, 0);
        // response[n] = '\0';
        // printf("n=%d, response:\n%s", n,response);

        if (strncmp(response, "HTTP/1.1 200", 12) != 0)
        {
            fprintf(stderr, "Invalid user or wrong password.\n");
            return -1;
        }
    }

    // Simple shell interface
    while (1)
    {   
        close(sockfd);
        sockfd = socket(AF_INET, SOCK_STREAM, 0);
        if (connect(sockfd, (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0)
        {
            ERR_EXIT("connect()");
        }
        printf("> ");
        fflush(stdout);
        
        memset(buffer, 0, BUFF_SIZE);
        // Read input
        if (fgets(input, BUFF_SIZE, stdin) == NULL)
        {
            break;
        }

        input[strcspn(input, "\n")] = '\0';
        char *command = strtok(input, " ");
        if(isspace(input[0]) || command == NULL) continue;
        char *argument = input + strlen(command) + 1;
        
        // Process commands
        if (strcmp(command, "get") == 0)
        {
            if (strlen(argument) == 0 || isspace(*argument))
            {
                fprintf(stderr, "Usage: get [file]\n");
                continue;
            }
            get_file(sockfd, buffer, argument, host, port, auth_header);
        }

        else if (strcmp(command, "put") == 0)
        {
            if (strlen(argument) == 0 || isspace(*argument)) // argument is the file's path
            {
                fprintf(stderr, "Usage: put [file]\n");
                continue;
            }
            close(sockfd);
            sockfd = socket(AF_INET, SOCK_STREAM, 0);
            if (connect(sockfd, (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0)
            {
                ERR_EXIT("connect()");
            }
            put_file(sockfd, buffer, argument, host, port, auth_header, 0);
        }
        else if (strcmp(command, "putv") == 0)
        {
            if (strlen(argument) == 0 || isspace(*argument))
            {
                fprintf(stderr, "Usage: putv [file]\n");
                continue;
            }
            put_file(sockfd, buffer, argument, host, port, auth_header, 1);
        }
        else if (strcmp(command, "quit") == 0)
        {
            printf("Bye.\n");
            close(sockfd);
            break;
        }
        else
        {
            fprintf(stderr, "Command Not Found.\n");
        }
    }

    close(sockfd);
    return 0;
}