#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <poll.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/sendfile.h>
#include <errno.h>
#include <ctype.h>
#include <dirent.h>
#include <pthread.h>
#include "utils/base64.h"

#define MAX_CLIENTS 120
#define BUFF_SIZE 8196
#define FILENAME_LEN 256
#define UPLOAD_DIR "web/files/"
#define SECRET_FILE "secret"
#define INDEX_FILE "web/index.html"
#define UPLOAD_FILE_PAGE "web/uploadf.html"
#define UPLOAD_VIDEO_PAGE "web/uploadv.html"
#define FILE_TEMPLATE_PATH "web/listf.rhtml"
#define VIDEO_TEMPLATE_PATH "web/listv.rhtml"
#define PLAYER_TEMPLATE_PATH "web/player.rhtml"
#define TEMP_DIR "web/temp/"
#define VIDEO_DIR "web/videos/"

#define ERR_EXIT(a) \
    {               \
        perror(a);  \
        exit(1);    \
    }

// 200
#define RESPONSE_200_FILE "HTTP/1.1 200 OK\r\n"          \
                     "Server: CN2024Server/1.0\r\n" \
                     "Content-Type: text/plain\r\n" \
                     "Content-Length: 14\r\n"        \
                     "\r\n"                         \
                     "File Uploaded\n"
                     
#define RESPONSE_200_VIDEO "HTTP/1.1 200 OK\r\n"          \
                        "Server: CN2024Server/1.0\r\n" \
                        "Content-Type: text/plain\r\n" \
                        "Content-Length: 15\r\n"        \
                        "\r\n"                         \
                        "Video Uploaded\n"

#define RESPONSE_200_HTML "HTTP/1.1 200 OK\r\n"          \
                          "Server: CN2024Server/1.0\r\n" \
                          "Content-Type: text/html\r\n"  \
                          "Content-Length: %d\r\n"       \
                          "\r\n%s"

// 401 Unauthorized Response
#define RESPONSE_401 "HTTP/1.1 401 Unauthorized\r\n"                   \
                     "Server: CN2024Server/1.0\r\n"                    \
                     "WWW-Authenticate: Basic realm=\"B11902098\"\r\n" \
                     "Content-Type: text/plain\r\n"                    \
                     "Content-Length: 13\r\n"                          \
                     "\r\n"                                            \
                     "Unauthorized\n"

// 404
#define RESPONSE_404 "HTTP/1.1 404 Not Found\r\n"   \
                     "Server: CN2024Server/1.0\r\n" \
                     "Content-Type: text/plain\r\n" \
                     "Content-Length: 10\r\n"       \
                     "\r\n"                         \
                     "Not Found\n"

// 405 Method Not Allowed Response
#define RESPONSE_405_GET "HTTP/1.1 405 Method Not Allowed\r\n" \
                         "Server: CN2024Server/1.0\r\n"        \
                         "Allow: GET\r\n"                      \
                         "Content-Length: 0\r\n"               \
                         "\r\n"

#define RESPONSE_405_POST "HTTP/1.1 405 Method Not Allowed\r\n" \
                          "Server: CN2024Server/1.0\r\n"        \
                          "Allow: POST\r\n"                     \
                          "Content-Length: 0\r\n"               \
                          "\r\n"

// 500
#define RESPONSE_500 "HTTP/1.1 500 Internal Server Error\r\n" \
                     "Server: CN2024Server/1.0\r\n"           \
                     "Content-Length: 0\r\n"                  \
                     "\r\n"

typedef struct
{
    const char *endpoint;
    const char *method;
} EndpointMethod;

EndpointMethod allowed_endpoints[] = {
    {"/", "GET"},
    {"/upload/file", "GET"},
    {"/upload/video", "GET"},
    {"/file/", "GET"},
    {"/video/", "GET"},
    // GET /video/{videoname}
    {"/api/file", "POST"},
    // GET /api/file/{filepath}
    {"/api/video", "POST"},
    // GET /api/video/{filepath}
    {NULL, NULL}};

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

// Helper function to check if the endpoint and method are allowed
int is_endpoint_defined(const char *request_path, const char *request_method)
{
    if ((strcmp(request_method, "GET") == 0) && (strncmp(request_path, "/video/", 7) == 0 || strncmp(request_path, "/api/file/", 10) == 0 || strncmp(request_path, "/api/video/", 11) == 0))
    {
        return 1;
    }
    for (int i = 0; allowed_endpoints[i].endpoint != NULL; i++)
    {
        if (strcmp(request_path, allowed_endpoints[i].endpoint) == 0)
        {
            if (strcmp(request_method, allowed_endpoints[i].method) == 0)
            {
                // printf("Is %s %s, Endpoint and method are allowed\n", allowed_endpoints[i].method, allowed_endpoints[i].endpoint);
                return 1; // Endpoint and method are allowed
            }
            else
            {
                // printf("Endpoint exists but method is not allowed\n");
                if (strcmp(request_path, "/api/file") == 0 || strcmp(request_path, "/api/video") == 0)
                {
                    return 2; // Endpoint exists but method is not allowed, allowed method = POST
                }
                return 3; // Endpoint exists but method is not allowed, allowed method = GET
            }
        }
    }
    // printf("Endpoint is not defined\n");
    return 0; // Endpoint is not defined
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

void* convert_video_to_dash(void* arg) {
    char *video_filepath = (char *)arg;
    
    // Extract the video name from the path
    char *videoname = strrchr(video_filepath, '/');
    if (videoname != NULL) {
        videoname++; // Skip the '/'

        // Prepare the output directory for the converted video
        char output_dir[FILENAME_LEN];
        snprintf(output_dir, sizeof(output_dir), "%s%s", VIDEO_DIR, videoname);
        mkdir(output_dir, 0777); // Create the directory if it doesn't exist

        // Prepare the ffmpeg command for DASH conversion
        char ffmpeg_command[1024];
        snprintf(ffmpeg_command, sizeof(ffmpeg_command),
                 "ffmpeg -re -i %s -c:a aac -c:v libx264 -map 0 -b:v:1 6M -s:v:1 1920x1080 -profile:v:1 high "
                 "-map 0 -b:v:0 144k -s:v:0 256x144 -profile:v:0 baseline -bf 1 -keyint_min 120 -g 120 "
                 "-sc_threshold 0 -b_strategy 0 -ar:a:1 22050 -use_timeline 1 -use_template 1 "
                 "-adaptation_sets \"id=0,streams=v id=1,streams=a\" -f dash %s/dash.mpd", 
                 video_filepath, output_dir);

        // Execute the ffmpeg command
        system(ffmpeg_command);

        // Optionally, log the completion
        printf("Video transcoding completed for: %s\n", video_filepath);
    }

    free(arg);
    return NULL;
}

void serve_file(int client_fd, const char *filepath)
{
    // Construct the full file path
    char full_path[BUFF_SIZE];
    snprintf(full_path, sizeof(full_path), "%s%s", UPLOAD_DIR, filepath);
    // printf("Try to serve file from %s\n", filepath);

    int file_fd = open(full_path, O_RDONLY);
    if (file_fd == -1)
    {
        perror("Error opening file");
        write(client_fd, RESPONSE_404, strlen(RESPONSE_404));
        return;
    }

    // Get the file size using fstat() (more efficient for file descriptors)
    struct stat statbuf;
    if (fstat(file_fd, &statbuf) == -1)
    {
        perror("Error getting file stats");
        close(file_fd);
        return;
    }
    off_t file_size = statbuf.st_size;

    // Get the MIME type based on file extension
    const char *mime_type = get_mime_type(filepath);

    // Prepare response header with the determined MIME type
    char header[BUFF_SIZE];
    snprintf(header, sizeof(header), "HTTP/1.1 200 OK\r\n"
                                     "Server: CN2024Server/1.0\r\n"
                                     "Content-Type: %s\r\n"
                                     "Content-Length: %ld\r\n"
                                     "\r\n",
             mime_type, file_size);

    // Send header
    write(client_fd, header, strlen(header));

    off_t offset = 0;
    ssize_t bytes_sent;
    while ((bytes_sent = sendfile(client_fd, file_fd, &offset, 209715200)) > 0) {
        printf("Sent %ld bytes\n", bytes_sent);
    }

    if (bytes_sent == -1) {
        perror("Error sending file");
    }

    close(file_fd);
}

void serve_video_file(int client_fd, const char *filepath)
{
    // Construct the full file path
    char full_path[BUFF_SIZE];
    snprintf(full_path, sizeof(full_path), "%s%s", VIDEO_DIR, filepath);
    printf("Try to serve file from %s\n", filepath);

    FILE *file = fopen(full_path, "rb");
    if (!file)
    {
        write(client_fd, RESPONSE_404, strlen(RESPONSE_404));
        return;
    }

    // Determine file size
    fseek(file, 0, SEEK_END);
    long file_size = ftell(file);
    fseek(file, 0, SEEK_SET);

    const char *mime_type = get_mime_type(filepath);

    char header[BUFF_SIZE];
    snprintf(header, sizeof(header), "HTTP/1.1 200 OK\r\n"
                                     "Server: CN2024Server/1.0\r\n"
                                     "Content-Type: %s\r\n"
                                     "Content-Length: %ld\r\n"
                                     "\r\n",
             mime_type, file_size);

    write(client_fd, header, strlen(header));

    char file_buffer[BUFF_SIZE];
    size_t bytes_read;
    while ((bytes_read = fread(file_buffer, 1, BUFF_SIZE, file)) > 0)
    {
        write(client_fd, file_buffer, bytes_read);
    }

    fclose(file);
}

void serve_html(int client_fd, const char *file_path)
{
    // Open the HTML file
    FILE *file = fopen(file_path, "r");
    if (!file)
    {
        perror("Failed to open HTML file");
        write(client_fd, RESPONSE_500, strlen(RESPONSE_500));
        return;
    }

    // Get the file size
    fseek(file, 0, SEEK_END);
    long file_size = ftell(file);
    fseek(file, 0, SEEK_SET);

    // Read the file contents
    char *file_content = malloc(file_size + 1);
    fread(file_content, 1, file_size, file);
    file_content[file_size] = '\0'; // Null-terminate

    // Prepare the response
    char response[BUFF_SIZE];
    snprintf(response, sizeof(response), RESPONSE_200_HTML, (int)file_size, file_content);

    // Send the response
    write(client_fd, response, strlen(response));

    // Clean up
    free(file_content);
    fclose(file);
}

void serve_file_list(int client_fd)
{
    FILE *template_file = fopen(FILE_TEMPLATE_PATH, "r");
    if (!template_file)
    {
        perror("Failed to open template file");
        return;
    }

    char template_buffer[4096];
    size_t template_size = fread(template_buffer, 1, sizeof(template_buffer) - 1, template_file);
    fclose(template_file);
    if (template_size <= 0)
    {
        perror("Failed to read template file");
        return;
    }
    template_buffer[template_size] = '\0'; // Null-terminate the template content

    // Prepare the file list in HTML format
    char file_list_html[2048] = ""; // Buffer to hold the HTML rows
    struct dirent *entry;
    DIR *dir = opendir(UPLOAD_DIR);
    if (!dir)
    {
        perror("Failed to open directory");
        return;
    }

    // Construct HTML rows for each file without the trailing newline
    int is_first = 1;
    while ((entry = readdir(dir)) != NULL)
    {
        if (entry->d_type == DT_REG) // Regular file
        {
            char row[512];
            char encoded_filename[256];
            url_encode(entry->d_name, encoded_filename, sizeof(encoded_filename));
            snprintf(row, sizeof(row), "<tr><td><a href=\"/api/file/%s\">%s</a></td></tr>", encoded_filename, entry->d_name);
            if (!is_first)
            {
                strncat(file_list_html, "\n", sizeof(file_list_html) - strlen(file_list_html) - 1);
            }
            strncat(file_list_html, row, sizeof(file_list_html) - strlen(file_list_html) - 1);
            is_first = 0;
        }
    }
    closedir(dir);

    // Replace `<?FILE_LIST?>` in the template with the generated file list
    char response[4096];
    char *file_list_placeholder = strstr(template_buffer, "<?FILE_LIST?>");
    if (file_list_placeholder)
    {
        *file_list_placeholder = '\0'; // Split template at placeholder
        snprintf(response, sizeof(response), "%s%s%s", template_buffer, file_list_html, file_list_placeholder + strlen("<?FILE_LIST?>"));
    }
    else
    {
        snprintf(response, sizeof(response), "%s", template_buffer);
    }

    // Send the final response to the client
    char header[256];
    snprintf(header, sizeof(header), "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: %lu\r\n\r\n", strlen(response));
    send(client_fd, header, strlen(header), 0);
    send(client_fd, response, strlen(response), 0);
}

void serve_video_list(int client_fd)
{
    FILE *template_file = fopen(VIDEO_TEMPLATE_PATH, "r");
    if (!template_file)
    {
        perror("Failed to open video template file");
        return;
    }

    char template_buffer[4096];
    size_t template_size = fread(template_buffer, 1, sizeof(template_buffer) - 1, template_file);
    fclose(template_file);
    if (template_size <= 0)
    {
        perror("Failed to read video template file");
        return;
    }
    template_buffer[template_size] = '\0'; // Null-terminate the template content

    // Prepare the video list in HTML format
    char video_list_html[2048] = ""; // Buffer to hold the HTML rows
    struct dirent *entry;
    DIR *dir = opendir(VIDEO_DIR);
    if (!dir)
    {
        perror("Failed to open video directory");
        return;
    }

    // Construct HTML rows for each directory (video folder)
    int is_first = 1;
    while ((entry = readdir(dir)) != NULL)
    {
        if (entry->d_type == DT_DIR && strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0)
        { // Only directories
            char row[512];
            char encoded_dirname[256];
            url_encode(entry->d_name, encoded_dirname, sizeof(encoded_dirname));
            snprintf(row, sizeof(row), "<tr><td><a href=\"/video/%s\">%s</a></td></tr>", encoded_dirname, entry->d_name);
            if (!is_first)
            {
                strncat(video_list_html, "\n", sizeof(video_list_html) - strlen(video_list_html) - 1);
            }
            strncat(video_list_html, row, sizeof(video_list_html) - strlen(video_list_html) - 1);
            is_first = 0;
        }
    }
    closedir(dir);

    // Replace `<?VIDEO_LIST?>` in the template with the generated video list
    char response[8192];
    char *video_list_placeholder = strstr(template_buffer, "<?VIDEO_LIST?>");
    if (video_list_placeholder)
    {
        *video_list_placeholder = '\0'; // Split template at placeholder
        snprintf(response, sizeof(response), "%s%s%s", template_buffer, video_list_html, video_list_placeholder + strlen("<?VIDEO_LIST?>"));
    }
    else
    {
        snprintf(response, sizeof(response), "%s", template_buffer);
    }

    // Send the final response to the client
    char header[256];
    snprintf(header, sizeof(header), 
    "HTTP/1.1 200 OK\r\n"
    "Server: CN2024Server/1.0\r\n"
    "Content-Type: text/html\r\n"
    "Content-Length: %lu\r\n\r\n", strlen(response));
    send(client_fd, header, strlen(header), 0);
    send(client_fd, response, strlen(response), 0);
}


void serve_video(int client_fd, const char *filepath) {
    // Open the player.rhtml template file
    FILE *template_file = fopen(PLAYER_TEMPLATE_PATH, "r");
    if (!template_file) {
        perror("Failed to open template file");
        return;
    }

    // Read the entire template into a buffer
    char template_content[8192];
    size_t template_size = fread(template_content, 1, sizeof(template_content) - 1, template_file);
    if (template_size == 0) {
        perror("Failed to read template file");
        fclose(template_file);
        return;
    }
    template_content[template_size] = '\0'; // Null-terminate the buffer
    fclose(template_file);

    // Prepare the video name and MPD URL
    char video_name[256];
    char mpd_url[512];
    
    snprintf(video_name, sizeof(video_name), "%s", filepath); 
    snprintf(mpd_url, sizeof(mpd_url), "\"/api/video/%s/dash.mpd\"", filepath); // Generate MPD URL

    // Replace <?VIDEO_NAME?> with the actual video name
    char *pos = strstr(template_content, "<?VIDEO_NAME?>");
    if (pos) {
        size_t len = strlen(video_name);
        memmove(pos + len, pos + 14, strlen(pos + 14) + 1); // Shift the remaining content
        memcpy(pos, video_name, len);
    }

    // Replace <?MPD_PATH?> with the actual MPD URL
    pos = strstr(template_content, "<?MPD_PATH?>");
    if (pos) {
        size_t len = strlen(mpd_url);
        memmove(pos + len, pos + 12, strlen(pos + 12) + 1); // Shift the remaining content
        memcpy(pos, mpd_url, len);
    }

    // Calculate the content length after modification
    size_t content_length = strlen(template_content);

    // Prepare the HTTP header
    char header[4096];
    int header_len = snprintf(header, sizeof(header), 
        "HTTP/1.1 200 OK\r\n"
        "Server: CN2024Server/1.0\r\n"
        "Content-Type: text/html\r\n"
        "Content-Length: %zu\r\n"
        "\r\n", content_length);
     
    // Send the HTTP header to the client
    send(client_fd, header, header_len, 0);

    // Send the modified content to the client
    send(client_fd, template_content, content_length, 0);
}

// Function to check basic authentication
int authenticate(const char *auth_header)
{
    if (!auth_header)
        return 0;

    size_t decoded_len = 0;
    unsigned char *decoded = base64_decode(auth_header, strlen(auth_header), &decoded_len);
    if (!decoded)
    {
        return 0;
    }
    // Ensure null-termination
    char *decoded_str = malloc(decoded_len + 1);
    if (!decoded_str)
    {
        free(decoded);
        return 0;
    }
    memcpy(decoded_str, decoded, decoded_len);
    decoded_str[decoded_len] = '\0';
    free(decoded);

    FILE *file = fopen(SECRET_FILE, "r");
    if (!file)
    {
        free(decoded_str);
        return 0;
    }

    char line[BUFF_SIZE];
    int is_authenticated = 0;
    while (fgets(line, sizeof(line), file))
    {
        line[strcspn(line, "\r\n")] = 0;
        // printf("Decoded=#%s#, line=#%s#\n", decoded_str, line);
        if (strcmp(decoded_str, line) == 0)
        {
            is_authenticated = 1;
            break;
        }
    }
    fclose(file);
    free(decoded_str);
    return is_authenticated;
}

int extract_content_length(const char *headers)
{
    char *content_len_str = strstr(headers, "Content-Length: ");
    int content_length = 0;
    if (content_len_str)
    {
        sscanf(content_len_str, "Content-Length: %d", &content_length);
    }
    return content_length;
}

char hex_to_char(char hex1, char hex2)
{
    char hex[] = {hex1, hex2, '\0'};
    return (char)strtol(hex, NULL, 16);
}

void url_decode(char *src, char *dest)
{
    char *p = src;
    while (*p)
    {
        if (*p == '%')
        {
            // Decode %XX hex encoding
            if (isxdigit(p[1]) && isxdigit(p[2]))
            {
                *dest++ = hex_to_char(p[1], p[2]);
                p += 3;
            }
            else
            {
                // If invalid, just skip % and copy next character
                *dest++ = *p++;
            }
        }
        else if (*p == '+')
        {
            // Replace + with space
            *dest++ = ' ';
            p++;
        }
        else
        {
            // Copy other characters directly
            *dest++ = *p++;
        }
    }
    *dest = '\0'; // Null-terminate the decoded string
}

int extract_boundary(char *buffer, char *boundary) {
    char *boundary_start = strstr(buffer, "boundary=");
    int boundary_len = 0;
    if (boundary_start) {
        boundary_start += 9;  // skip "boundary="
        char *boundary_end = strchr(boundary_start, '\r');
        if (boundary_end) {
            boundary_len = boundary_end - boundary_start;
            strncpy(boundary, boundary_start, boundary_len);
            boundary[boundary_len] = '\0';
        }
        return boundary_len;
    }
    return 0;
}

int extract_filename(char *buffer, char *filename) {
    char *filename_start = strstr(buffer, "filename=\"");
    if (filename_start) {
        filename_start += 10;  // Skip the "filename=\""
        char *filename_end = strchr(filename_start, '\"');
        if (filename_end) {
            size_t filename_len = filename_end - filename_start;
            strncpy(filename, filename_start, filename_len);
            filename[filename_len] = '\0';
        }
        return 1;
    }
    return 0;
}

void *my_memmem(const void *haystack, size_t haystack_len, const void *needle, size_t needle_len) {
    if (needle_len == 0) {
        return (void *)haystack;  // If the needle is empty, return the start of the haystack.
    }

    const unsigned char *h = (const unsigned char *)haystack;
    const unsigned char *n = (const unsigned char *)needle;

    // Iterate over the haystack, but stop early if there's not enough room for the needle
    for (size_t i = 0; i <= haystack_len - needle_len; i++) {
        // Compare current position in haystack with the needle
        if (h[i] == n[0]) {
            // First byte matches, check the rest of the needle
            size_t j = 1;
            while (j < needle_len && h[i + j] == n[j]) {
                j++;
            }

            // If the entire needle matches, return the pointer to the match
            if (j == needle_len) {
                return (void *)(h + i);
            }
        }
    }

    // Return NULL if no match is found
    return NULL;
}

void handle_file_upload_abandoned(char *buffer, int client_fd, ssize_t bytes_recv)
{
    char boundary[256];
    char filename[FILENAME_LEN];
    buffer[BUFF_SIZE] = '\0';
    // printf("handle file upload abandoned\n");
    int boundary_len = extract_boundary(buffer, boundary);
    int overlap_size = boundary_len + 10;
    // printf("Len=%d, Boundary: %s\n", boundary_len, boundary);
    char* usable_buffer = buffer + overlap_size;
    size_t usable_buffer_size = BUFF_SIZE - overlap_size;
    char *file_data_start = NULL;
    char *file_data_end = NULL;
    int content_in_first_receive = 0;

    if(extract_filename(buffer, filename)){
        file_data_start = strstr(buffer, filename);
        file_data_start = strstr(file_data_start, "\r\n\r\n") + 4;
        content_in_first_receive = 1;
    }else{
        memset(buffer, 0, BUFF_SIZE);
        bytes_recv = recv(client_fd, usable_buffer, usable_buffer_size, 0); // This is the second receive
        extract_filename(usable_buffer, filename);
        file_data_start = strstr(usable_buffer, "\r\n\r\n") + 4;  // Skip headers and empty line
    }
    // file_data_end = strstr(file_data_start, boundary);
    file_data_end = (char *)my_memmem(file_data_start, (buffer + BUFF_SIZE) - file_data_start, boundary, boundary_len);

    if(file_data_end){
        size_t file_data_len = file_data_end - file_data_start - 4; // Exclude "\r\n--"
        // printf("Content in one chunk.\n");
        if((*(file_data_end + boundary_len + 1) == '-' && *(file_data_end + boundary_len + 1) == '-') ||
            (my_memmem(file_data_end + boundary_len, BUFF_SIZE, boundary, boundary_len) != NULL)){
            // printf("last boundary detected\n");
        }else{
            // printf("Recv the last chunk.\n");
            bytes_recv = recv(client_fd, usable_buffer, usable_buffer_size, 0);
        }
    }else{
        // printf("Received content in chunks:\n");
        int abandoned = 0;
        if(content_in_first_receive){
            abandoned = file_data_start - buffer;
            // printf("abandoned=%d\n", abandoned);
        }else{
            abandoned = file_data_start - usable_buffer;
        }
        int safe_to_write = bytes_recv - abandoned - overlap_size;
        memcpy(buffer, usable_buffer + usable_buffer_size - overlap_size, overlap_size);
        
        while(1){
            memset(usable_buffer, 0, usable_buffer_size);
            bytes_recv = recv(client_fd, usable_buffer, usable_buffer_size, 0);
            if (bytes_recv <= 0) {
                // printf("Received no more data or connection closed\n");
                break;
            }
            safe_to_write = bytes_recv - overlap_size;

            file_data_end = (char *)my_memmem(buffer, BUFF_SIZE, boundary, boundary_len);
            if(file_data_end){
                // printf("file data end\n");
                if(*(file_data_end + boundary_len + 1) == '-' && *(file_data_end + boundary_len + 1) == '-' ||
                    (my_memmem(file_data_end + boundary_len, BUFF_SIZE, boundary, boundary_len) != NULL)){
                    // printf("last boundary detected\n");
                    break;
                }else{
                    // printf("Recv the last chunk.\n");
                    bytes_recv = recv(client_fd, usable_buffer, usable_buffer_size, 0);
                }
                break;
            }else{
                memcpy(buffer, usable_buffer + safe_to_write, overlap_size);
            }
        }
    }
}

// Function to handle file upload
void handle_file_upload(char *buffer, int client_fd, ssize_t bytes_recv)
{
    char boundary[256];
    char filename[FILENAME_LEN];
    buffer[BUFF_SIZE] = '\0';
    
    int boundary_len = extract_boundary(buffer, boundary);
    int overlap_size = boundary_len + 10;
    // printf("Len=%d, Boundary: %s\n", boundary_len, boundary);
    char* usable_buffer = buffer + overlap_size;
    size_t usable_buffer_size = BUFF_SIZE - overlap_size;
    char *file_data_start = NULL;
    char *file_data_end = NULL;
    int content_in_first_receive = 0;

    if(extract_filename(buffer, filename)){
        file_data_start = strstr(buffer, filename);
        file_data_start = strstr(file_data_start, "\r\n\r\n") + 4;
        content_in_first_receive = 1;
        // printf("Filename: %s, file_data_start: %s\n", filename, file_data_start);
    }else{
        memset(buffer, 0, BUFF_SIZE);
        bytes_recv = recv(client_fd, usable_buffer, usable_buffer_size, 0); // This is the second receive
        // printf("Second received %ld bytes:###\n%s###", bytes_recv, usable_buffer);
        extract_filename(usable_buffer, filename);
        // printf("Second received: Filename: %s\n", filename);
        file_data_start = strstr(usable_buffer, "\r\n\r\n") + 4;  // Skip headers and empty line
    }
    char filepath[FILENAME_LEN + sizeof(UPLOAD_DIR)];
    snprintf(filepath, sizeof(filepath), "%s%s", UPLOAD_DIR, filename);

    int file_fd = open(filepath, O_WRONLY | O_CREAT | O_TRUNC, 0777);
    if (file_fd == -1) {
        perror("Failed to open file for writing");
        send(client_fd, RESPONSE_404, strlen(RESPONSE_404), 0);
        return;
    }

    // file_data_end = strstr(file_data_start, boundary); 
    file_data_end = (char *)my_memmem(file_data_start, (buffer + BUFF_SIZE) - file_data_start, boundary, boundary_len);
    if(file_data_end){
        size_t file_data_len = file_data_end - file_data_start - 4; // Exclude "\r\n--"
        write(file_fd, file_data_start, file_data_len);
        if((*(file_data_end + boundary_len + 1) == '-' && *(file_data_end + boundary_len + 1) == '-') ||
            (my_memmem(file_data_end + boundary_len, BUFF_SIZE, boundary, boundary_len) != NULL)){
            // printf("last boundary detected\n");
        }else{
            // printf("Recv the last chunk.\n");
            bytes_recv = recv(client_fd, usable_buffer, usable_buffer_size, 0);
        }
    }else{
        int abandoned = 0;
        if(content_in_first_receive){
            abandoned = file_data_start - buffer;
        }else{
            abandoned = file_data_start - usable_buffer;
        }
        int safe_to_write = bytes_recv - abandoned - overlap_size;
        size_t bytes_write = write(file_fd, file_data_start, safe_to_write);
        // printf("write %ld bytes from file start, leave overlap\n", bytes_write);
        memcpy(buffer, usable_buffer + usable_buffer_size - overlap_size, overlap_size);
        
        while(1){
            memset(usable_buffer, 0, usable_buffer_size);
            bytes_recv = recv(client_fd, usable_buffer, usable_buffer_size, 0);
            if (bytes_recv <= 0) {
                // End of stream or error, break out of loop
                printf("Received no more data or connection closed\n");
                break;
            }
            // printf("bytes recv=%ld\n", bytes_recv);
            safe_to_write = bytes_recv - overlap_size;
            // printf("safe to write %d bytes\n", safe_to_write);

            file_data_end = (char *)my_memmem(buffer, BUFF_SIZE, boundary, boundary_len);
            if(file_data_end){
                // printf("file_data_end:%s\n", file_data_end);
                bytes_write = write(file_fd, buffer, file_data_end - buffer - 4);
                // printf("write %ld bytes from the whole buffer including overlap excluding boundary\n", bytes_write);
                if((*(file_data_end + boundary_len + 1) == '-' && *(file_data_end + boundary_len + 1) == '-') ||
                    (my_memmem(file_data_end + boundary_len, BUFF_SIZE, boundary, boundary_len) != NULL)){
                    // printf("last boundary detected\n");
                    break;
                }else{
                    // printf("Recv the last chunk.\n");
                    bytes_recv = recv(client_fd, usable_buffer, usable_buffer_size, 0);
                }
                // printf("Exiting loop\n");
                break;
            }else{
                bytes_write = write(file_fd, buffer, safe_to_write + overlap_size);
                // printf("write %ld bytes from buffer (include previous overlap), leave overlap\n", bytes_write);
                memcpy(buffer, usable_buffer + safe_to_write, overlap_size);
            }
        }
    }
    close(file_fd);
    send(client_fd, RESPONSE_200_FILE, strlen(RESPONSE_200_FILE), 0);
}

void handle_video_upload(char *buffer, int client_fd, ssize_t bytes_recv)
{
    char boundary[256];
    char filename[FILENAME_LEN];
    buffer[BUFF_SIZE] = '\0';
    
    int boundary_len = extract_boundary(buffer, boundary);
    int overlap_size = boundary_len + 10;
    // printf("Handle video upload\n");
    // printf("Len=%d, Boundary: %s\n", boundary_len, boundary);
    char* usable_buffer = buffer + overlap_size;
    size_t usable_buffer_size = BUFF_SIZE - overlap_size;
    char *file_data_start = NULL;
    char *file_data_end = NULL;
    int content_in_first_receive = 0;

    if(extract_filename(buffer, filename)){
        file_data_start = strstr(buffer, filename);
        file_data_start = strstr(file_data_start, "\r\n\r\n") + 4;
        content_in_first_receive = 1;
        // printf("Filename: %s, file_data_start: %s\n", filename, file_data_start);
    }else{
        memset(buffer, 0, BUFF_SIZE);
        bytes_recv = recv(client_fd, usable_buffer, usable_buffer_size, 0); // This is the second receive
        // printf("Second received %ld bytes:###\n%s###", bytes_recv, usable_buffer);
        extract_filename(usable_buffer, filename);
        // printf("Second received: Filename: %s\n", filename);
        file_data_start = strstr(usable_buffer, "\r\n\r\n") + 4;  // Skip headers and empty line
    }
    char filepath[FILENAME_LEN + sizeof(TEMP_DIR)];
    snprintf(filepath, sizeof(filepath), "%s%s", TEMP_DIR, filename);

    int file_fd = open(filepath, O_WRONLY | O_CREAT | O_TRUNC, 0777);
    if (file_fd == -1) {
        perror("Failed to open file for writing");
        send(client_fd, RESPONSE_404, strlen(RESPONSE_404), 0);
        return;
    }

    file_data_end = (char *)my_memmem(file_data_start, (buffer + BUFF_SIZE) - file_data_start, boundary, boundary_len);
    if(file_data_end){
        size_t file_data_len = file_data_end - file_data_start - 4; // Exclude "\r\n--"
        write(file_fd, file_data_start, file_data_len);
        if((*(file_data_end + boundary_len + 1) == '-' && *(file_data_end + boundary_len + 1) == '-') ||
            (my_memmem(file_data_end + boundary_len, BUFF_SIZE, boundary, boundary_len) != NULL)){
            // printf("last boundary detected\n");
        }else{
            // printf("Recv the last chunk.\n");
            bytes_recv = recv(client_fd, usable_buffer, usable_buffer_size, 0);
        }
    }else{
        int abandoned = 0;
        if(content_in_first_receive){
            abandoned = file_data_start - buffer;
            // printf("abandoned=%d\n", abandoned);
        }else{
            abandoned = file_data_start - usable_buffer;
        }
        int safe_to_write = bytes_recv - abandoned - overlap_size;
        size_t bytes_write = write(file_fd, file_data_start, safe_to_write);
        // printf("write %ld bytes from file start, leave overlap\n", bytes_write);
        memcpy(buffer, usable_buffer + usable_buffer_size - overlap_size, overlap_size);
        
        while(1){
            memset(usable_buffer, 0, usable_buffer_size);
            bytes_recv = recv(client_fd, usable_buffer, usable_buffer_size, 0);
            if (bytes_recv <= 0) {
                // End of stream or error, break out of loop
                printf("Received no more data or connection closed\n");
                break;
            }
            // printf("bytes recv=%ld\n", bytes_recv);
            safe_to_write = bytes_recv - overlap_size;
            // printf("safe to write %d bytes\n", safe_to_write);

            file_data_end = (char *)my_memmem(buffer, BUFF_SIZE, boundary, boundary_len);
            if(file_data_end){
                // printf("file_data_end:%s\n", file_data_end);
                bytes_write = write(file_fd, buffer, file_data_end - buffer - 4);
                // printf("write %ld bytes from the whole buffer including overlap excluding boundary\n", bytes_write);
                if((*(file_data_end + boundary_len + 1) == '-' && *(file_data_end + boundary_len + 1) == '-') ||
                    (my_memmem(file_data_end + boundary_len, BUFF_SIZE, boundary, boundary_len) != NULL)){
                    // printf("last boundary detected\n");
                    break;
                }else{
                    // printf("Recv the last chunk.\n");
                    bytes_recv = recv(client_fd, usable_buffer, usable_buffer_size, 0);
                }
                break;
            }else{
                bytes_write = write(file_fd, buffer, safe_to_write + overlap_size);
                // printf("write %ld bytes from buffer (include previous overlap), leave overlap\n", bytes_write);
                memcpy(buffer, usable_buffer + safe_to_write, overlap_size);
            }
        }
    }
    close(file_fd);
    send(client_fd, RESPONSE_200_VIDEO, strlen(RESPONSE_200_VIDEO), 0);

    char *video_filepath = strdup(filepath);  // allocates memory on the heap
    pthread_t transcoding_thread;
    pthread_create(&transcoding_thread, NULL, convert_video_to_dash, video_filepath); 
    pthread_detach(transcoding_thread);  // Detach the thread so it can run independently
}

int close_or_not(char* buffer){
    char* ptr = strstr(buffer, "Connection: ");
    if(ptr != NULL){
        ptr += 12;
        // printf("#Connection: %c\n", *ptr);
        if(*ptr == 'k' || *ptr == 'K') return 0; // Keep alive
        else if(*ptr == 'c' || *ptr == 'C') return 1; // Close
        else{
            // printf("close_connection() error\n");
            return 0;
        }
    }else{
        // printf("Connection field not found\n");
        return 0;
    }
}

int main(int argc, char *argv[])
{
    if (argc != 2)
    {
        fprintf(stderr, "Usage: %s [port]\n", argv[0]);
        return -1;
    }

    int listenfd, connfd, port = atoi(argv[1]);
    struct sockaddr_in server_addr, client_addr;
    socklen_t client_addr_len = sizeof(client_addr);
    struct pollfd clients[MAX_CLIENTS];
    char buffer[BUFF_SIZE + 1];
    buffer[BUFF_SIZE] = '\0';

    // Ensure the directory structure exists
    if (mkdir(UPLOAD_DIR, 0777) && errno != EEXIST)
    {
        perror("Failed to create directory web/files");
        exit(1);
    }

    if (mkdir(VIDEO_DIR, 0777) && errno != EEXIST)
    {
        perror("Failed to create directory web/files");
        exit(1);
    }

    if (mkdir(TEMP_DIR, 0777) && errno != EEXIST)
    {
        perror("Failed to create directory web/files");
        exit(1);
    }
    // Setup and bind server
    if ((listenfd = socket(AF_INET, SOCK_STREAM, 0)) < 0)
        ERR_EXIT("socket()");
    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    server_addr.sin_port = htons(port);

    if (bind(listenfd, (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0)
        ERR_EXIT("bind()");
    if (listen(listenfd, 3) < 0)
        ERR_EXIT("listen()");
    printf("Server is listening on port %d\n", port);

    // Initialize clients array for poll
    clients[0].fd = listenfd;
    clients[0].events = POLLIN;
    for (int i = 1; i < MAX_CLIENTS; i++)
        clients[i].fd = -1;

    while (1)
    {
        int poll_count = poll(clients, MAX_CLIENTS, -1);
        if (poll_count < 0)
            ERR_EXIT("poll()");

        // Handle new connections
        if (clients[0].revents & POLLIN)
        {
            connfd = accept(listenfd, (struct sockaddr *)&client_addr, &client_addr_len);
            if (connfd < 0)
            {
                perror("accept()");
                continue;
            }
            for (int i = 1; i < MAX_CLIENTS; i++)
            {
                if (clients[i].fd == -1)
                {
                    clients[i].fd = connfd;
                    clients[i].events = POLLIN;
                    printf("New client connected on fd %d\n", connfd);
                    break;
                }
            }
        }

        // Process data from clients
        for (int i = 1; i < MAX_CLIENTS; i++)
        {
            if (clients[i].revents & POLLIN)
            {
                printf("Client %d, fd = %d sends request:\n", i, clients[i].fd);
                memset(buffer, 0, BUFF_SIZE);
                ssize_t n = recv(clients[i].fd, buffer, BUFF_SIZE, 0);
                if (n > 0)
                {
                    printf("Received data:\n%s\n", buffer);
                }
                else if (n <= 0)
                {
                    printf("Client on fd %d disconnected\n", clients[i].fd);
                    close(clients[i].fd);
                    clients[i].fd = -1;
                    continue;
                }

                char request_method[8], request_path[256];
                sscanf(buffer, "%s %s", request_method, request_path);
                // printf("%s %s\n", request_method, request_path);
                
                int close_flag = close_or_not(buffer);
                int endpoint_check = is_endpoint_defined(request_path, request_method);
                if (endpoint_check == 0)
                {
                    // Endpoint is not defined
                    send(clients[i].fd, RESPONSE_404, strlen(RESPONSE_404), 0);
                    goto done_handling_request;
                }
                else if (endpoint_check == 2)
                {
                    // Method not allowed for the defined endpoint, allowed = POST
                    send(clients[i].fd, RESPONSE_405_POST, strlen(RESPONSE_405_POST), 0);
                    goto done_handling_request;
                }
                else if (endpoint_check == 3)
                {
                    // Method not allowed for the defined endpoint, Allow: POST
                    send(clients[i].fd, RESPONSE_405_GET, strlen(RESPONSE_405_GET), 0);
                    goto done_handling_request;
                }

                // Check if authorization is required
                int auth_required = (strcmp(request_path, "/upload/file") == 0 ||
                                     strcmp(request_path, "/upload/video") == 0 ||
                                     strcmp(request_method, "POST") == 0);

                if (auth_required)
                {
                    char *auth_header = strstr(buffer, "Authorization: Basic ");
                    if (!auth_header)
                    {
                        printf("Unauthorized\n");
                        if(strcmp(request_method, "POST") == 0){
                            handle_file_upload_abandoned(buffer, clients[i].fd, n);
                        }
                        send(clients[i].fd, RESPONSE_401, strlen(RESPONSE_401), 0);
                        goto done_handling_request;
                    }

                    // Validate the credential
                    auth_header += 21;
                    char auth_value[BUFF_SIZE];
                    int auth_length = strcspn(auth_header, "\r\n");
                    strncpy(auth_value, auth_header, auth_length);
                    auth_value[auth_length] = '\0';

                    if (!authenticate(auth_value))
                    {
                        printf("Wrong account or password\n");
                        if(strcmp(request_method, "POST") == 0){
                            handle_file_upload_abandoned(buffer, clients[i].fd, n);
                        }
                        send(clients[i].fd, RESPONSE_401, strlen(RESPONSE_401), 0);
                        goto done_handling_request;
                    }
                }

                // Process POST /api/file for file uploads
                if (strncmp(buffer, "GET / HTTP/1.1", 14) == 0)
                {
                    serve_html(clients[i].fd, INDEX_FILE);
                }
                else if (strncmp(buffer, "GET /upload/file HTTP/1.1", 25) == 0)
                {
                    serve_html(clients[i].fd, UPLOAD_FILE_PAGE);
                }
                else if (strncmp(buffer, "GET /upload/video HTTP/1.1", 26) == 0)
                {
                    serve_html(clients[i].fd, UPLOAD_VIDEO_PAGE);
                }
                else if (strncmp(buffer, "GET /file/ HTTP/1.1", 19) == 0)
                {
                    serve_file_list(clients[i].fd);
                }
                else if (strncmp(buffer, "GET /video/ HTTP/1.1", 20) == 0)
                {
                    serve_video_list(clients[i].fd);
                }
                else if (strncmp(buffer, "GET /video/", 11) == 0)
                {
                    // Extract the file path from the request
                    char *filepath = buffer + 11;
                    char *end_of_path = strchr(filepath, ' ');
                    if (end_of_path)
                        *end_of_path = '\0'; // Null-terminate the filepath
                    char decoded_filepath[512];
                    url_decode(filepath, decoded_filepath);
                    printf("filepath=%s, decoded_filepath=%s\n", filepath, decoded_filepath);
                    serve_video(clients[i].fd, decoded_filepath);
                }
                else if (strncmp(buffer, "POST /api/file HTTP/1.1", 23) == 0)
                {
                    handle_file_upload(buffer, clients[i].fd, n);
                }
                else if (strncmp(buffer, "GET /api/file/", 14) == 0)
                {
                    // Extract the file path from the request
                    char *filepath = buffer + 14;
                    char *end_of_path = strchr(filepath, ' ');
                    if (end_of_path)
                        *end_of_path = '\0'; // Null-terminate the filepath
                    char decoded_filepath[512];
                    url_decode(filepath, decoded_filepath);
                    printf("filepath=%s, decoded_filepath=%s\n", filepath, decoded_filepath);
                    serve_file(clients[i].fd, decoded_filepath);
                }
                else if (strncmp(buffer, "POST /api/video HTTP/1.1", 24) == 0)
                {
                    handle_video_upload(buffer, clients[i].fd, n);
                }
                else if (strncmp(buffer, "GET /api/video/", 15) == 0)
                {
                    // Extract the file path from the request
                    char *filepath = buffer + 15;
                    char *end_of_path = strchr(filepath, ' ');
                    if (end_of_path)
                        *end_of_path = '\0'; // Null-terminate the filepath
                    char decoded_filepath[512];
                    url_decode(filepath, decoded_filepath);
                    printf("filepath=%s, decoded_filepath=%s\n", filepath, decoded_filepath);
                    serve_video_file(clients[i].fd, decoded_filepath);
                }
                else
                {
                    fprintf(stderr, "Internal server error\n");
                    // send(clients[i].fd, RESPONSE_500, strlen(RESPONSE_500), 0);
                }
            done_handling_request:
                if(close_flag){
                    close(clients[i].fd);
                    clients[i].fd = -1;
                    continue;
                }
                clients[i].revents &= ~POLLIN;
            }
        }
    }

    close(listenfd);
    return 0;
}